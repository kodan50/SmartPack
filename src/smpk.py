"""SmartPack's archive logic, shared by the smartpack command and the GUI.

A .smpk file is a plain tar holding:
  manifest.json.xz   every entry: type, permissions, time, size, SHA-256, where its data is,
                     and "holes": stretches left out because they appear earlier elsewhere
  *.tar.xz           ordinary files (xz, with a filter chosen by content)
  stored.tar         files that do not compress
  models.tpak        model files in a format tensorpack understands
"""
import bisect, concurrent.futures, hashlib, io, json, lzma, os, re, shutil, stat, struct, subprocess, sys, tarfile, tempfile
import ntpath, threading, time, traceback

HERE = os.path.dirname(os.path.realpath(__file__))
PACKER = os.path.join(HERE, "tensorpack.exe" if os.name == "nt" else "tensorpack")
BLOCK = 1 << 20
# Windows cannot create some names that Linux allows. SMARTPACK_WINDOWS_NAMES applies
# the rules on any system, for testing.
WINDOWS_RULES = os.name == "nt" or bool(os.environ.get("SMARTPACK_WINDOWS_NAMES"))


class Error(Exception):
    """A failure to report. `code` becomes the exit status (see "Exit status" in README.md)."""

    def __init__(self, message="", code=1):
        super().__init__(message)
        self.code = code


class Cancelled(Exception):
    """Raised by a progress callback to stop compress() or extract(); nothing is left behind."""


# a windowed program on Windows must not flash a console for each program it runs
NO_WINDOW = {"creationflags": subprocess.CREATE_NO_WINDOW} if os.name == "nt" else {}


def packer():
    if not os.access(PACKER, os.X_OK):
        raise Error("tensorpack is missing; run compile.sh, then use the smartpack in build/")
    return PACKER


def show(name):
    """A name that is safe to print (no control characters or undecodable bytes)."""
    return "".join(c if c.isprintable() else "?" for c in name)


# ------------------------------------------------------------------ progress and log
def size_text(n):
    for unit in ("bytes", "KB", "MB", "GB"):
        if n < 1000:
            return f"{n} {unit}" if unit == "bytes" else f"{n:.1f} {unit}"
        n /= 1000
    return f"{n:.1f} TB"


def time_text(seconds):
    s = int(seconds)
    return f"{s // 3600}:{s // 60 % 60:02}:{s % 60:02}"


def file_text(current, name_width=None):
    """current is (number, how many, name, bytes done, size)."""
    i, count, name, pos, size = current
    name = show(name)
    if name_width is not None and len(name) > name_width:
        name = "..." + name[len(name) - max(name_width - 3, 0):]
    return f"file {i}/{count} {name}  {size_text(pos)} of {size_text(size)}"


class Reporter:
    """A progress callback that keeps a status line on `screen` and a log in `log`
    (either may be None). A thread redraws, so the clock runs even while a single
    step takes a long time."""
    LOG_EVERY = 60

    def __init__(self, log=None, screen=None):
        self.screen = screen
        self.live = bool(screen) and screen.isatty()
        self.path, self.log = log, None
        if log:
            try:
                self.log = open(log, "a", encoding="utf-8", errors="replace")
            except OSError as x:
                self.path = None
                print(f"warning: no log: {show(str(x))}", file=sys.stderr)
        self.lock = threading.RLock()
        self.stop = threading.Event()
        self.started = self.logged = self.printed = time.monotonic()
        self.done, self.total, self.what, self.current = 0, 0, "", None
        self.since, self.shown_file, self.drawn = None, None, False
        self.thread = threading.Thread(target=self._tick, daemon=True)
        self.thread.start()

    def __call__(self, done, total, what, current=None):
        with self.lock:
            # text after a comma is a changing detail, not a new step
            changed = what.split(", ")[0] != self.what.split(", ")[0] and not what.startswith("scanning")
            self.done, self.total, self.what, self.current = done, total, what, current
            if changed:
                self.note(what)
            # the time left is only known once all that remains is one kind of work
            if self.since is None and what.startswith(("packing", "extracting")):
                self.since = (time.monotonic(), done)
            # one log line for each file being packed or extracted
            if current and what.startswith(("packing", "extracting")) and current[:3] != self.shown_file:
                self.shown_file = current[:3]
                self.note(f"  file {current[0]}/{current[1]} {show(current[2])} ({size_text(current[4])})")

    def status(self, width=None):
        parts = [self.what or "starting"]
        if self.total:
            parts[0] = f"{100 * min(self.done, self.total) / self.total:3.0f}% " + parts[0]
        tail = []
        if self.since and self.what.startswith(("packing", "extracting")) and not self.what.endswith(": looking for duplicates") and ": finishing" not in self.what:
            seconds, moved = time.monotonic() - self.since[0], self.done - self.since[1]
            if seconds > 30 and moved > 0:
                tail.append(f"{size_text(int(moved / seconds))}/s, about {time_text((self.total - self.done) * seconds / moved)} left")
        tail.append(time_text(time.monotonic() - self.started))
        if self.current:
            room = None
            if width:
                room = max(width - len(" | ".join(parts + tail)) - len(file_text(self.current, 0)) - 4, 12)
            parts.append(file_text(self.current, room))
        return " | ".join(parts + tail)

    def _clear(self):
        if self.drawn:
            self.screen.write("\r\x1b[K" if os.name != "nt" else "\r" + " " * (self._width() - 1) + "\r")
            self.drawn = False

    def _width(self):
        return shutil.get_terminal_size((100, 24)).columns

    def _tick(self):
        while not self.stop.wait(0.5):
            with self.lock:
                if not self.what:
                    continue
                now = time.monotonic()
                try:
                    if self.live:
                        width = self._width() - 1
                        line = self.status(width)[:width]
                        self._clear()
                        self.screen.write("\r" + line)
                        self.screen.flush()
                        self.drawn = True
                    elif self.screen and now - self.printed >= self.LOG_EVERY:
                        self.printed = now
                        print(self.status(), file=self.screen, flush=True)
                    if now - self.logged >= self.LOG_EVERY:
                        self.logged = now
                        self.note(self.status())
                except (OSError, ValueError):
                    self.screen = None              # the terminal went away; keep logging
                    self.live = self.drawn = False

    def note(self, text):
        """A line for the log only."""
        with self.lock:
            if self.log:
                try:
                    self.log.write(time.strftime("%Y-%m-%d %H:%M:%S  ") + text + "\n")
                    self.log.flush()
                except OSError:
                    self.log = None

    def say(self, text, file=None):
        """A message for both the screen and the log."""
        with self.lock:
            self.note(text)
            try:
                if self.screen:
                    self._clear()
                    self.screen.flush()
                print(text, file=file or sys.stdout, flush=True)
            except (OSError, ValueError):
                pass

    def failed(self, why):
        """Record why the work stopped, and where it was."""
        with self.lock:
            if self.what:
                self.note("stopped at: " + self.status())
            self.note(why)

    def close(self):
        self.stop.set()
        self.thread.join()
        with self.lock:
            try:
                if self.screen:
                    self._clear()
                    self.screen.flush()
                if self.log:
                    self.log.close()
            except (OSError, ValueError):
                pass
            self.log = None


def say(progress, text, file=None):
    if isinstance(progress, Reporter):
        progress.say(text, file)
    else:
        print(text, file=file or sys.stdout, flush=True)


def windows_name_problem(name):
    """Why Windows cannot create this "/"-separated name, or "" if it can."""
    for part in name.split("/"):
        if any(ord(c) < 32 or c in '<>:"\\|?*' for c in part):
            return "it contains a character Windows does not allow"
        if part.endswith((" ", ".")):
            return "it ends in a space or a dot"
        stem = part.split(".")[0].rstrip(" ").upper()
        if stem in ("CON", "PRN", "AUX", "NUL") or (len(stem) == 4 and stem[:3] in ("COM", "LPT") and stem[3] in "123456789"):
            return "it is a reserved device name"
    return ""


CASE_HELP = ('Extract on Linux, or into a folder an Administrator has made case-sensitive: '
             'fsutil file setCaseSensitiveInfo "FOLDER" enable')


def has_case_clash(entries):
    return len({e["name"].lower() for e in entries}) < len(entries)


def check_windows_names(entries, case_sensitive=False):
    seen = {}
    for e in entries:
        why = windows_name_problem(e["name"])
        if why:
            raise Error(f"cannot be created on Windows: {show(e['name'])} ({why})", 5)
        other = seen.setdefault(e["name"].lower(), e["name"])
        if other != e["name"] and not case_sensitive:
            raise Error(f"names that Windows treats as one file: {show(other)} and {show(e['name'])}. {CASE_HELP}", 5)


def case_clashes(entries):
    """Groups of names that differ only in capitals, each a sorted list."""
    groups = {}
    for e in entries:
        groups.setdefault(e["name"].lower(), set()).add(e["name"])
    return [sorted(g) for g in groups.values() if len(g) > 1]


def preflight(entries, dest, windows=None, case_ok=None, free=None):
    """Look at what the archive holds and where it is going, before any data is written.
    Returns ([(blocks, text)], case_sensitive): `blocks` means extraction cannot work as it
    stands. windows, case_ok and free exist for tests: whether to apply Windows rules,
    whether the destination tells capitals apart, and its free bytes."""
    windows = WINDOWS_RULES if windows is None else windows
    dest = os.path.abspath(dest)
    notes, case_sensitive = [], False
    if windows:
        bad = [(e["name"], windows_name_problem(e["name"])) for e in entries]
        bad = [b for b in bad if b[1]]
        if bad:
            notes.append((True, f"{len(bad)} name(s) cannot be created on Windows, for example "
                                f"{show(bad[0][0])} ({bad[0][1]})"))
        clashes = case_clashes(entries)
        if clashes:
            case_sensitive = case_sensitive_under(dest) if case_ok is None else case_ok
            pair = " and ".join(show(n) for n in clashes[0][:2])
            if case_sensitive:
                notes.append((False, f"{len(clashes)} set(s) of names differ only in capitals (for example "
                                     f"{pair}); this folder tells them apart, so they will be kept"))
            else:
                notes.append((True, f"{len(clashes)} set(s) of names differ only in capitals (for example "
                                    f"{pair}), and Windows treats each set as one file in this folder. {CASE_HELP}"))
        longest = max((len(dest) + 1 + len(e["name"]) for e in entries), default=0)
        if longest >= 260:
            notes.append((False, f"the longest path would be {longest} characters; "
                                 "SmartPack uses Windows' long-path form for it, so no setting is needed"))
        links = sum(e["type"] == "symlink" for e in entries)
        if links:
            notes.append((False, f"{links} symbolic link(s): Windows creates them only with Administrator "
                                 "rights or Developer Mode; otherwise they are left out with a warning"))
    need = sum(e.get("size", 0) for e in entries)
    if free is None:
        folder = dest
        while folder and not os.path.isdir(folder) and os.path.dirname(folder) != folder:
            folder = os.path.dirname(folder)
        try:
            free = shutil.disk_usage(folder).free
        except OSError:
            free = None
    if free is not None and need > free:
        notes.append((False, f"the files take {size_text(need)} but only {size_text(free)} is free there"))
    return notes, case_sensitive


def case_sensitive_under(folder):
    """Whether folders made inside `folder` tell names that differ only in capitals
    apart. Tried, not asked: two levels down, since that is where files will go.
    SMARTPACK_CASE_SENSITIVE=1 says yes on any system other than Windows, for testing."""
    if os.name != "nt":
        return bool(os.environ.get("SMARTPACK_CASE_SENSITIVE"))
    while folder and not os.path.isdir(folder):
        parent = os.path.dirname(folder)
        if parent == folder:
            return False
        folder = parent
    try:
        top = tempfile.mkdtemp(prefix=".smpk-case-", dir=folder)
    except OSError:
        return False
    try:
        inner = tempfile.mkdtemp(dir=top)
        open(os.path.join(inner, "a"), "xb").close()
        try:
            open(os.path.join(inner, "A"), "xb").close()
        except FileExistsError:
            return False
        return sorted(os.listdir(inner)) == ["A", "a"]
    except OSError:
        return False
    finally:
        shutil.rmtree(top, onerror=_force_remove)


def folder_is_case_sensitive(path):
    """Whether Windows has marked this folder case-sensitive (fsutil asks the file system)."""
    try:
        r = subprocess.run(["fsutil", "file", "queryCaseSensitiveInfo", path], capture_output=True, text=True, **NO_WINDOW)
    except OSError:
        return False
    return r.returncode == 0 and "is enabled" in r.stdout


def long_path(path, force=False, windows=None):
    """On Windows, a path of 240 or more characters in the extended-length form, which
    is not limited to 260; any other path is returned as it was. force: always."""
    windows = os.name == "nt" if windows is None else windows
    if not windows or path.startswith("\\\\?\\") or (len(path) < 240 and not force):
        return path
    path = ntpath.abspath(path)         # also turns "/" into "\" and removes "." and ".."
    if path.startswith("\\\\"):
        return "\\\\?\\UNC\\" + path[2:]
    return "\\\\?\\" + path


def sha256(path, tick=None):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while b := f.read(BLOCK):
            h.update(b)
            if tick:
                tick(len(b))
    return h.hexdigest()


def run_packer(args, input=None, report=None):
    """Run tensorpack. With report, its output is captured and report(fraction done,
    file number or None, bytes into that file) is called as it goes; report may raise
    to stop it."""
    if report is None:
        if subprocess.run([packer(), *args], input=input, **NO_WINDOW).returncode:
            raise Error("tensorpack failed")
        return
    p = subprocess.Popen([packer(), *args], stdin=subprocess.DEVNULL if input is None else subprocess.PIPE,
                         stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
                         env={**os.environ, "SMARTPACK_PROGRESS": "1"}, **NO_WINDOW)
    try:
        if input is not None:
            p.stdin.write(input)
            p.stdin.close()
        tail = b""
        while chunk := p.stderr.read1(4096):
            tail = (tail + chunk)[-4000:]
            done = re.findall(rb"(?:packing|decoding) +([0-9.]+)%[^\r\n]*?file (\d+) at (\d+) ", tail)
            if done:
                part, index, at = done[-1]
                report(min(float(part) / 100, 1.0), int(index), int(at))
            else:
                report(0.0, None, 0)
        if p.wait():
            why = re.findall(rb"error: ([^\r\n]+)", tail)
            raise Error("tensorpack failed" + (": " + why[-1].decode(errors="replace") if why else ""))
    finally:
        if p.poll() is None:
            p.kill()
            p.wait()


# ------------------------------------------------------------------ scanning
MAX_DEPTH = 200
# Windows gives a folder's listing with each file's size and time but not its identity;
# asking per file costs a round trip each on a network share.
LAZY_LINKS = os.name == "nt"


def file_id(path):
    """What makes two names the same file (for hard links and folder loops), or None."""
    st = os.stat(long_path(path), follow_symlinks=False)
    return (st.st_dev, st.st_ino) if st.st_ino else None


def scan(inputs, progress=None):
    """Walk the inputs like tar does: each is stored under its own base name.
    progress(0, 0, what) is called a few times a second, and may raise to stop."""
    entries, tops, inodes, above, last = [], set(), {}, set(), 0.0

    def add(path, name, st, depth):
        nonlocal last
        if progress and time.monotonic() - last > 0.2:
            last = time.monotonic()
            progress(0, 0, f"scanning: {len(entries)} found, in {show(os.path.dirname(name))[-60:]}")
        mode = stat.S_IMODE(st.st_mode)
        if os.name == "nt":
            # Windows has no permission bits; say what they would mean elsewhere
            mode = 0o755 if stat.S_ISDIR(st.st_mode) else 0o644 if mode & stat.S_IWRITE else 0o444
        e = {"name": name, "mode": mode, "mtime": st.st_mtime_ns}
        if stat.S_ISLNK(st.st_mode):
            e.update(type="symlink", target=os.readlink(long_path(path)))
        elif stat.S_ISDIR(st.st_mode):
            e["type"] = "dir"
        elif stat.S_ISREG(st.st_mode):
            key = None if LAZY_LINKS or st.st_nlink < 2 else (st.st_dev, st.st_ino)
            if key and key in inodes:
                e.update(type="hardlink", target=inodes[key])
            else:
                if key:
                    inodes[key] = name
                e.update(type="file", size=st.st_size, path=long_path(path))
        else:
            say(progress, f"skipping (socket, pipe or device): {show(path)}", sys.stderr)
            return
        entries.append(e)
        if e["type"] != "dir":
            return
        # a file server can show a link to a parent folder as a real folder: do not go round for ever
        here = file_id(path)
        if here in above or depth >= MAX_DEPTH:
            raise Error(f"folder loops back onto itself, or is nested too deeply: {show(path)}")
        if here:
            above.add(here)
        with os.scandir(long_path(path)) as listing:
            children = sorted(listing, key=lambda c: c.name)
        if os.name == "nt":
            # Windows (and its view of a Linux share) cannot tell names apart that differ only in capitals
            seen = {}
            for c in children:
                other = seen.setdefault(c.name.lower(), c.name)
                if other != c.name and not folder_is_case_sensitive(path):
                    raise Error(f"Windows cannot tell {show(other)} and {show(c.name)} apart, in {show(path)}. "
                                "If the files are on a Linux or NAS share, run SmartPack on the machine that holds them; "
                                "if the folder is on local NTFS, an Administrator can make it case-sensitive: "
                                f'fsutil file setCaseSensitiveInfo "{path}" enable')
        for child in children:
            add(child.path, name + "/" + child.name, child.stat(follow_symlinks=False), depth + 1)
        above.discard(here)

    for p in inputs:
        full = os.path.abspath(p)
        top = os.path.basename(full)
        if not top:
            raise Error("cannot archive the filesystem root")
        if top in tops:
            raise Error(f"two inputs are both named {show(top)}")
        tops.add(top)
        add(full, top, os.lstat(long_path(full)), 0)
    return entries


# ------------------------------------------------------------------ choosing a method
def wav_step(head):
    """Bytes per sample frame of a PCM WAV, else 0."""
    if head[:4] != b"RIFF" or head[8:12] != b"WAVE":
        return 0
    at = head.find(b"fmt ")
    if at < 0 or at + 24 > len(head):
        return 0
    fmt, step = struct.unpack_from("<H", head, at + 8)[0], struct.unpack_from("<H", head, at + 20)[0]
    return step if fmt in (1, 0xFFFE) and 1 <= step <= 256 else 0


def samples(path, size, piece=256 << 10):
    with open(path, "rb") as f:
        if size <= 3 * piece:
            return f.read()
        out = []
        for k in (1, 3, 5):
            f.seek((size - piece) * k // 6)
            out.append(f.read(piece))
        return b"".join(out)


def model_files(paths):
    """The paths whose format and number types tensorpack can handle."""
    if not paths:
        return set()
    r = subprocess.run([packer(), "probe"], input=b"".join(os.fsencode(p) + b"\0" for p in paths),
                       stdout=subprocess.PIPE, **NO_WINDOW)
    found = r.stdout.split()
    if r.returncode or len(found) != len(paths):
        raise Error("tensorpack could not examine the files")
    return {p for p, name in zip(paths, found) if name != b"-"}


def classify(path, size):
    """Method for a file that is not a model."""
    with open(path, "rb") as f:
        head = f.read(4096)
    if size < 64 << 10:
        return "general"
    data = samples(path, size)
    plain = len(lzma.compress(data, preset=1))
    step = wav_step(head)
    if step:
        delta = [{"id": lzma.FILTER_DELTA, "dist": step}, {"id": lzma.FILTER_LZMA2, "preset": 1}]
        n = len(lzma.compress(data, format=lzma.FORMAT_XZ, filters=delta))
        if n < 0.98 * plain:
            return f"audio-{step}"
    if plain > 0.97 * len(data):
        return "stored"
    # x86 / x86-64 programs and libraries
    if (head[:4] == b"\x7fELF" and head[18:20] in (b"\x03\0", b"\x3e\0")) or head[:2] == b"MZ":
        return "programs"
    return "general"


def xz_command(group):
    cmd = ["xz", "-c", "-T0", "--memlimit-compress=50%"]
    if group == "programs":
        return cmd + ["--x86", "--lzma2=preset=9"]
    if group.startswith("audio-"):
        return cmd + [f"--delta=dist={int(group[6:])}", "--lzma2=preset=9"]
    return cmd + ["-9"]


def use_xz_program():
    """The xz program is faster (all cores); SMARTPACK_PYTHON_LZMA forces Python's own, for testing."""
    return not os.environ.get("SMARTPACK_PYTHON_LZMA") and shutil.which("xz") is not None


def lzma_filters(group):
    """The same filters xz_command asks for."""
    lz = {"id": lzma.FILTER_LZMA2, "preset": 9}
    if group == "programs":
        return [{"id": lzma.FILTER_X86}, lz]
    if group.startswith("audio-"):
        return [{"id": lzma.FILTER_DELTA, "dist": int(group[6:])}, lz]
    return [lz]


# Without the xz program, blocks are compressed in parallel with Python's lzma. Each
# is a complete xz stream; streams placed end to end are still one valid .xz file.
XZ_BLOCK = 192 << 20                # what xz itself uses at -9
XZ_MEMORY = 900 << 20               # per thread: the compressor at -9, and its block


def total_memory():
    try:
        if os.name == "nt":
            import ctypes

            class Status(ctypes.Structure):
                _fields_ = [("length", ctypes.c_ulong), ("load", ctypes.c_ulong)] + \
                           [(n, ctypes.c_ulonglong) for n in ("total", "free", "page", "pagefree", "virt", "virtfree", "ext")]
            status = Status(length=ctypes.sizeof(Status))
            return status.total if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(status)) else 4 << 30
        return os.sysconf("SC_PHYS_PAGES") * os.sysconf("SC_PAGE_SIZE")
    except (OSError, ValueError, AttributeError):
        return 4 << 30


def xz_threads():
    """As many as there are cores, using at most half of the memory."""
    return max(1, min(os.cpu_count() or 1, total_memory() // 2 // XZ_MEMORY))


class ParallelXz:
    """A writable file that compresses to `out` on several threads (lzma releases the
    interpreter lock). tick(bytes) is called as blocks finish, and while waiting."""
    def __init__(self, out, filters, tick=None):
        self.out, self.filters, self.tick = out, filters, tick
        self.threads = xz_threads()
        self.pool = concurrent.futures.ThreadPoolExecutor(self.threads)
        self.buffer, self.queue, self.blocks = bytearray(), [], 0

    def write(self, data):
        self.buffer += data
        while len(self.buffer) >= XZ_BLOCK:
            self.submit(bytes(self.buffer[:XZ_BLOCK]))
            del self.buffer[:XZ_BLOCK]
        if self.tick:
            self.tick(0)
        return len(data)

    def submit(self, block):
        while len(self.queue) >= self.threads:
            self.take()
        self.blocks += 1
        job = self.pool.submit(lzma.compress, block, format=lzma.FORMAT_XZ, check=lzma.CHECK_CRC64, filters=self.filters)
        self.queue.append((job, len(block)))

    def take(self):
        job, size = self.queue[0]
        while not concurrent.futures.wait([job], timeout=0.2).done:
            if self.tick:
                self.tick(0)                    # lets a cancel through
        self.queue.pop(0)
        self.out.write(job.result())
        if self.tick:
            self.tick(size)

    def __enter__(self):
        return self

    def __exit__(self, kind, value, traceback):
        try:
            if kind is None:
                if self.buffer or not self.blocks:
                    self.submit(bytes(self.buffer))
                while self.queue:
                    self.take()
        finally:
            for job, _ in self.queue:
                job.cancel()
            # after a cancel or error, do not wait for blocks already being compressed
            self.pool.shutdown(wait=not self.queue)


# ------------------------------------------------------------------ repeated data
def find_repeats(files, progress=None):
    """Give each file that repeats earlier data e["holes"] = [[offset, length,
    name of the source file, offset in it], ...]. Returns the bytes left out."""
    files = [e for e in files if e["size"] >= 64 << 10]
    if not files:
        return 0
    with tempfile.TemporaryFile() as names, tempfile.TemporaryFile() as found:
        names.write(b"".join(os.fsencode(e["path"]) + b"\0" for e in files))
        names.seek(0)
        p = subprocess.Popen([packer(), "repeats"], stdin=names, stdout=found, stderr=subprocess.DEVNULL, **NO_WINDOW)
        try:
            while True:
                if progress:
                    progress()
                try:
                    p.wait(timeout=0.5)
                    break
                except subprocess.TimeoutExpired:
                    pass
        finally:
            if p.poll() is None:
                p.kill()
                p.wait()
        if p.returncode:
            raise Error("tensorpack could not compare the files")
        found.seek(0)
        saved = 0
        for line in found:
            f, off, length, src, src_off = map(int, line.split())
            files[f].setdefault("holes", []).append([off, length, files[src]["name"], src_off])
            saved += length
    return saved


class Skipping:
    """Reads a file leaving out its holes. Everything, holes included, passes through
    `f`, so a Hashing underneath still sees the whole file."""
    def __init__(self, f, holes):
        self.f, self.holes, self.at, self.next = f, holes, 0, 0

    def _pass(self, n):
        while n:
            b = self.f.read(min(n, BLOCK))
            if not b:
                break
            n -= len(b)
            self.at += len(b)

    def read(self, n):
        out = []
        while n:
            if self.next < len(self.holes) and self.at >= self.holes[self.next][0]:
                self._pass(self.holes[self.next][1])
                self.next += 1
                continue
            limit = self.holes[self.next][0] - self.at if self.next < len(self.holes) else n
            b = self.f.read(min(n, limit))
            if not b:
                break
            out.append(b)
            n -= len(b)
            self.at += len(b)
        return b"".join(out)

    def finish(self):
        while self.next < len(self.holes):
            self.read(BLOCK)
            if self.next < len(self.holes):
                self._pass(self.holes[self.next][0] - self.at + self.holes[self.next][1])
                self.next += 1


def literal_size(e):
    """The bytes of a file that are stored in its group."""
    return e["size"] - sum(h[1] for h in e.get("holes", ()))


# ------------------------------------------------------------------ compress
class Hashing:
    def __init__(self, f, tick=None):
        self.f, self.h, self.tick = f, hashlib.sha256(), tick

    def read(self, n=-1):
        b = self.f.read(n)
        self.h.update(b)
        if self.tick:
            self.tick(len(b))
        return b


def write_tar(stream, files, tick=None, begin=None):
    with tarfile.open(fileobj=stream, mode="w|", format=tarfile.PAX_FORMAT) as tar:
        for number, e in enumerate(files, 1):
            if begin:
                begin(number, len(files), e)
            info = tarfile.TarInfo(e["name"])
            info.size, info.mode, info.mtime = literal_size(e), e["mode"], e["mtime"] // 10**9
            with open(e["path"], "rb") as f:
                r = Hashing(f, tick)
                s = Skipping(r, e.get("holes", []))
                tar.addfile(info, s)
                s.finish()
                if f.read(1) or r.h.hexdigest() != e["sha256"]:
                    raise Error(f"file changed while being archived: {show(e['path'])}")


def compress(archive, inputs, progress=None):
    """progress(bytes done, bytes in all, what is happening), optional."""
    archive = os.path.abspath(archive)
    if os.path.lexists(archive):
        raise Error(f"{archive} already exists", 5)
    real = os.path.normcase(os.path.realpath(archive))
    for p in inputs:
        if os.path.isdir(p) and not os.path.islink(p) and real.startswith(os.path.normcase(os.path.join(os.path.realpath(p), ""))):
            raise Error("the archive must not be inside a folder being archived")
    say(progress, "scanning...")
    entries = scan(inputs, progress)
    # every file is read once to checksum it, and every distinct one again to pack it
    done, total, doing = 0, 2 * sum(e.get("size", 0) for e in entries), "reading files"

    current = None                  # [number, how many, name, bytes done, size] of the file in hand

    def tick(n):
        nonlocal done
        done = min(done + n, total)
        if progress:
            progress(done, total, doing, current and tuple(current))

    def begin(number, count, e):
        nonlocal current
        current = [number, count, e["name"], 0, e["size"]]
        tick(0)

    def moved(n, counted=True):     # n bytes of the file in hand have been read
        if current:
            current[3] = min(current[3] + n, current[4])
        tick(n if counted else 0)

    groups, first, unique, linked = {}, {}, [], {}
    count, number = sum(e["type"] == "file" for e in entries), 0
    for e in entries:
        if e["type"] != "file":
            continue
        number += 1
        begin(number, count, e)
        e["sha256"] = sha256(e["path"], moved)
        if LAZY_LINKS:
            e["size"] = os.path.getsize(e["path"])      # a folder listing can lag behind
        key = (e["size"], e["sha256"])
        if LAZY_LINKS and key in first:
            # hard links have identical content, so only these need asking about
            if key not in linked:
                linked[key] = {file_id(first[key]["path"]): first[key]["name"]}
            this = file_id(e["path"])
            if this and this in linked[key]:
                e["type"], e["target"] = "hardlink", linked[key][this]
                del e["size"], e["sha256"]
                continue
            linked[key][this] = e["name"]
        if e["size"] and key in first:
            e["same_as"] = first[key]["name"]           # identical content is stored once
            continue
        first[key] = e
        unique.append(e)
    total = done + sum(e["size"] for e in unique)
    current, doing = None, "examining the files"
    tick(0)
    models = model_files([e["path"] for e in unique])
    for number, e in enumerate(unique, 1):
        begin(number, len(unique), e)
        e["group"] = "models" if e["path"] in models else classify(e["path"], e["size"])
        groups.setdefault(e["group"], []).append(e)

    current, doing = None, "looking for repeated data"
    tick(0)
    repeated = find_repeats([e for g in sorted(groups) if g != "models"
                             for e in sorted(groups[g], key=lambda e: (os.path.splitext(e["name"])[1], e["name"]))],
                            lambda: tick(0))
    say(progress, f"repeated data  {repeated / 1e6:12.1f} MB, stored once")

    with tempfile.TemporaryDirectory(prefix=".smpk-", dir=os.path.dirname(archive)) as tmp:
        members = []
        for group in sorted(groups):
            files = groups[group]
            size = sum(e["size"] for e in files)
            doing = f"packing {group} ({len(files)} file(s))"
            current = None
            say(progress, f"{group:10} {len(files):7} file(s) {size / 1e6:12.1f} MB")
            tick(0)
            if group == "models":
                member = "models.tpak"
                # tensorpack is told each file's path and the name to store it under
                names = b"".join(os.fsencode(e["path"]) + b"\0" + os.fsencode(e["name"]) + b"\0" for e in files)
                doing += ": looking for duplicates"
                tick(0)
                report = None
                if progress:
                    def report(f, index, at, files=files, size=size):
                        if index is None or index >= len(files):
                            progress(done, total, doing)
                            return
                        e = files[index]
                        progress(done + int(f * size), total, f"packing models ({len(files)} file(s))",
                                 (index + 1, len(files), e["name"], min(at, e["size"]), e["size"]))
                run_packer(["-I", "c", os.path.join(tmp, member)], input=names, report=report)
                done += size
            elif group == "stored":
                member = "stored.tar"
                with open(os.path.join(tmp, member), "wb") as out:
                    write_tar(out, files, moved, begin)
            else:
                member = group + ".tar.xz"
                # similar files next to each other compress better
                files.sort(key=lambda e: (os.path.splitext(e["name"])[1], e["name"]))
                with open(os.path.join(tmp, member), "wb") as out:
                    if not use_xz_program():
                        # no xz program (Windows): same format, on all cores
                        with ParallelXz(out, lzma_filters(group), tick) as z:
                            write_tar(z, files, lambda n: moved(n, counted=False), begin)
                        members.append(member)
                        continue
                    with open(os.path.join(tmp, "xz.messages"), "w+b") as messages:
                        xz = subprocess.Popen(xz_command(group), stdin=subprocess.PIPE, stdout=out, stderr=messages, **NO_WINDOW)

                        def why():
                            messages.seek(0)
                            return show(messages.read()[-1000:].decode(errors="replace").strip())

                        try:
                            write_tar(xz.stdin, files, moved, begin)
                            xz.stdin.close()
                            current, finishing = None, doing + ": finishing"
                            while True:
                                doing = f"{finishing}, {size_text(os.path.getsize(out.name))} written"
                                tick(0)
                                try:
                                    xz.wait(timeout=0.5)
                                    break
                                except subprocess.TimeoutExpired:
                                    pass
                        except BrokenPipeError:
                            xz.kill()
                            xz.wait()
                            raise Error(f"xz stopped early: {why()}")
                        except BaseException:
                            xz.kill()
                            xz.wait()
                            raise
                        if xz.returncode:
                            raise Error(f"xz failed ({xz.returncode}): {why()}")
            members.append(member)
        current, doing = None, "writing the archive"
        tick(0)
        clean = [{k: v for k, v in e.items() if k != "path"} for e in entries]
        manifest = lzma.compress(json.dumps({"format": "smpk", "version": 3, "entries": clean}).encode())
        partial = os.path.join(tmp, "archive")
        with tarfile.open(partial, "w", format=tarfile.PAX_FORMAT) as tar:
            info = tarfile.TarInfo("manifest.json.xz")
            info.size = len(manifest)
            tar.addfile(info, io.BytesIO(manifest))
            for m in members:
                path = os.path.join(tmp, m)
                with open(path, "rb") as f:
                    member = tar.gettarinfo(path, arcname=m)
                    current = [members.index(m) + 1, len(members), m, 0, member.size]

                    def copied(n):
                        current[3] += n
                        tick(0)

                    tar.addfile(member, Hashing(f, copied))
                os.remove(path)
        current, doing = None, "flushing to disk"
        tick(0)
        with open(partial, "r+b") as f:             # Windows can only flush a file opened for writing
            os.fsync(f.fileno())
        if os.path.lexists(archive):
            raise Error(f"{archive} appeared while packing; not overwriting it", 5)
        os.rename(partial, archive)
    before = sum(e.get("size", 0) for e in entries)
    after = os.path.getsize(archive)
    say(progress, f"{len(entries)} entries, {before} -> {after} bytes ({100 * after / max(before, 1):.2f}%)")


# ------------------------------------------------------------------ reading
def read_manifest(tar):
    try:
        data = lzma.decompress(tar.extractfile("manifest.json.xz").read())
        m = json.loads(data)
        if m["format"] != "smpk" or m["version"] != 3:
            raise Error("unsupported archive version", 3)
        entries = m["entries"]
        # never trust names from an archive: no absolute paths, "..", or paths through links
        kinds = {}
        for e in entries:
            name, kind = e["name"], e["type"]
            parts = name.split("/")
            if any(p in ("", ".", "..") or "\0" in p for p in parts) or name in kinds:
                raise Error(f"unsafe or repeated name in archive: {show(name)}", 3)
            if len(parts) > 1 and kinds.get("/".join(parts[:-1])) != "dir":
                raise Error(f"entry has no parent folder: {show(name)}", 3)
            if kind not in ("file", "dir", "symlink", "hardlink"):
                raise Error("unknown entry type", 3)
            ref = e.get("target") if kind == "hardlink" else e.get("same_as")
            if (kind == "hardlink" or ref is not None) and kinds.get(ref) != "file":
                raise Error(f"bad reference in archive: {show(name)}", 3)
            kinds[name] = kind
        check_holes(entries)
        return entries
    except Error:
        raise
    except Exception as x:
        raise Error(f"not a valid .smpk archive ({x})", 3)


def check_holes(entries):
    """Holes must lie inside their file, in order, and be filled from data that is stored."""
    files = {e["name"]: e for e in entries if e["type"] == "file" and "same_as" not in e and e.get("group") != "models"}
    holed = [e for e in entries if "holes" in e]
    for e in holed:
        end = 0
        if files.get(e["name"]) is not e:
            raise Error(f"bad holes in archive: {show(e['name'])}", 3)
        for off, length, src, src_off in e["holes"]:
            if not (all(type(v) is int for v in (off, length, src_off)) and off >= end and length > 0
                    and off + length <= e["size"] and src in files and 0 <= src_off <= files[src]["size"] - length):
                raise Error(f"bad holes in archive: {show(e['name'])}", 3)
            end = off + length
    starts = {e["name"]: [h[0] for h in e["holes"]] for e in holed}
    for e in holed:
        for off, length, src, src_off in e["holes"]:
            if src in starts:
                i = bisect.bisect_right(starts[src], src_off + length - 1) - 1
                if i >= 0 and sum(files[src]["holes"][i][:2]) > src_off:
                    raise Error(f"bad holes in archive: {show(e['name'])}", 3)


def _force_remove(function, path, _):
    """rmtree helper: Windows will not delete read-only files until they are made writable."""
    os.chmod(path, stat.S_IWRITE)
    function(path)


def selection(entries, base, select):
    """(entries to write out, entries needed to make them) for the items named in
    `select`, which are directly inside the archive folder `base`. None = everything.
    Needed also covers parent folders, and files that chosen ones are copies of or
    hard links to."""
    if select is None:
        return entries, entries
    prefix = base + "/" if base else ""
    roots = {prefix + name for name in select}
    known = {e["name"] for e in entries}
    if roots - known:
        raise Error(f"not in the archive: {show(min(roots - known))}", 6)

    def inside(name):
        while name:
            if name in roots:
                return True
            name = name.rpartition("/")[0]
        return False

    chosen = [e for e in entries if inside(e["name"])]
    need = {e["name"] for e in chosen}
    byname = {e["name"]: e for e in entries}
    todo = list(need)
    while todo:
        e = byname[todo.pop()]
        refs = [e.get("target") if e["type"] == "hardlink" else e.get("same_as")] + [h[2] for h in e.get("holes", ())]
        for ref in refs:
            if ref and ref not in need:
                need.add(ref)
                todo.append(ref)
    for name in list(need):
        while name := name.rpartition("/")[0]:
            need.add(name)
    return chosen, [e for e in entries if e["name"] in need]


def extract(archive, dest, test=False, select=None, base="", progress=None):
    """Extract (or, with test, verify and discard). Returns the number of warnings.

    select, base: only these items of the archive folder `base`; they are written
    directly into dest. progress(bytes done, bytes in all, what is happening)."""
    warnings = 0
    with tarfile.open(archive, "r:") as tar:
        every = read_manifest(tar)
        chosen, entries = selection(every, base, select)
        if select is None:
            base = ""
        prefix = base + "/" if base else ""
        # before any data is written: what the archive needs against what the destination offers
        notes, case_sensitive = preflight(entries, dest)
        for blocks, text in notes:
            if not blocks:
                say(progress, f"note: {text}", sys.stderr)
        stops = [text for blocks, text in notes if blocks]
        if stops:
            raise Error("cannot extract here, nothing was written: " + "; ".join(stops), 5)
        if WINDOWS_RULES:
            if case_sensitive:
                os.environ["SMARTPACK_CASE_SENSITIVE"] = "1"                  # tensorpack too
            check_windows_names(entries, case_sensitive)
        tops = [e["name"] for e in chosen if e["name"].rpartition("/")[0] == base]
        if not test:
            os.makedirs(dest, exist_ok=True)
            for t in tops:
                if os.path.lexists(long_path(os.path.join(dest, t[len(prefix):]))):
                    raise Error(f"{show(os.path.join(dest, t[len(prefix):]))} already exists; nothing was extracted", 5)
        done, total, doing = 0, sum(e.get("size", 0) for e in entries), "extracting"
        current = None                  # as in compress()

        def tick(n):
            nonlocal done
            done += n
            if current:
                current[3] = min(current[3] + n, current[4])
            if progress:
                progress(done, total, doing, current and tuple(current))

        stage = tempfile.mkdtemp(prefix=".smpk-extract-", dir=dest)
        try:
            full = lambda name: long_path(os.path.join(stage, name))
            for e in entries:
                if e["type"] == "dir":
                    os.mkdir(full(e["name"]), 0o700)
            wanted = {}
            for e in entries:
                if e["type"] == "file" and "same_as" not in e:
                    wanted.setdefault(e["group"], {})[e["name"]] = e
            for group, files in wanted.items():
                current = None
                say(progress, f"extracting {show(group)} ({len(files)} file(s))...")
                doing = f"extracting {show(group)} ({len(files)} file(s))"
                tick(0)
                if group == "models":
                    info = tar.getmember("models.tpak")
                    cut = ["-s", str(info.offset_data), str(info.size)]
                    listing = subprocess.run([packer(), *cut, "l", archive], capture_output=True, **NO_WINDOW)
                    found = {}
                    for line in listing.stdout.split(b"\n"):
                        if line:
                            _, digest, name = line.split(None, 2)
                            found[os.fsdecode(name)] = digest.decode()
                    expected = {e["name"]: e["sha256"] for e in every if e.get("group") == "models" and "same_as" not in e}
                    if listing.returncode or found != expected:
                        raise Error("model data does not match the manifest", 4)
                    names = [] if len(files) == len(expected) else list(files)
                    # Windows limits a command line; past that, decode them all and discard the rest
                    if sum(len(n) + 3 for n in names) > 30000:
                        names = []
                    size = sum(e["size"] for e in files.values())
                    report = None
                    if progress:
                        def report(f, index, at, order=list(found), files=files, size=size):
                            now = None
                            if index is not None and index < len(order) and order[index] in files:
                                e = files[order[index]]
                                now = (list(files).index(e["name"]) + 1, len(files), e["name"], min(at, e["size"]), e["size"])
                            progress(done + int(f * size), total, doing, now)
                    run_packer([*cut, "x", archive, long_path(stage, force=True), *names], report=report)
                    tick(size)
                    continue
                member = "stored.tar" if group == "stored" else group + ".tar.xz"
                everything = sum(e.get("group") == group and "same_as" not in e for e in every) == len(files)
                raw = tar.extractfile(member)
                if group != "stored":
                    raw = lzma.LZMAFile(raw)
                left = dict(files)
                with tarfile.open(fileobj=raw, mode="r|") as inner:
                    for item in inner:
                        e = left.pop(item.name, None)
                        if e is None and not everything:
                            continue                # a file that was not asked for
                        if e is None or not item.isreg():
                            raise Error(f"unexpected data in {member}", 4)
                        current = [len(files) - len(left), len(files), e["name"], 0, e["size"]]
                        tick(0)
                        src, h = inner.extractfile(item), hashlib.sha256()
                        if item.size != literal_size(e):
                            raise Error(f"unexpected data in {member}", 4)
                        with open(full(item.name), "xb") as out:
                            def copy(n):
                                while n:
                                    b = src.read(min(n, BLOCK))
                                    if not b:
                                        raise Error(f"{member} ends early", 4)
                                    h.update(b)
                                    out.write(b)
                                    tick(len(b))
                                    n -= len(b)

                            for off, length, _, _ in e.get("holes", ()):
                                copy(off - out.tell())
                                out.seek(length, 1)
                            copy(e["size"] - out.tell())
                            out.truncate(e["size"])
                        if "holes" not in e and h.hexdigest() != e["sha256"]:
                            raise Error(f"checksum mismatch: {show(item.name)}", 4)
                        if not left and not everything:
                            break                   # nothing more is wanted from this group
                if left:
                    raise Error(f"{member} is missing {len(left)} file(s)", 4)
            current, doing = None, "putting repeated data back"
            for e in entries:
                if "holes" not in e:
                    continue
                with open(full(e["name"]), "r+b") as out:
                    for off, length, name, src_off in e["holes"]:
                        with open(full(name), "rb") as src:
                            src.seek(src_off)
                            out.seek(off)
                            while length:
                                b = src.read(min(length, BLOCK))
                                if not b:
                                    raise Error(f"repeated data is missing: {show(e['name'])}", 4)
                                out.write(b)
                                tick(len(b))
                                length -= len(b)
                if sha256(full(e["name"])) != e["sha256"]:
                    raise Error(f"checksum mismatch: {show(e['name'])}", 4)
            doing = "copying duplicate files"
            for e in entries:
                if "same_as" in e:
                    shutil.copyfile(full(e["same_as"]), full(e["name"]))
                    if sha256(full(e["name"]), tick) != e["sha256"]:
                        raise Error(f"checksum mismatch: {show(e['name'])}", 4)
            # links come after all file data, so nothing is ever written through one
            for e in entries:
                if e["type"] == "hardlink":
                    os.link(full(e["target"]), full(e["name"]))
                elif e["type"] == "symlink":
                    try:
                        # Windows must be told whether the link points at a folder
                        isdir = os.path.isdir(os.path.join(os.path.dirname(full(e["name"])), e["target"]))
                        os.symlink(e["target"], full(e["name"]), target_is_directory=isdir)
                    except OSError as x:
                        if os.name != "nt":
                            raise
                        # Windows lets only administrators, or Developer Mode, make symbolic links
                        if not warnings:
                            say(progress, "warning: Windows only lets Administrators, or Developer Mode, create symbolic links. "
                                          "Links are left out, not replaced by copies: a copy would stop following the file "
                                          "it pointed at, and the link was probably a link for a reason.", sys.stderr)
                        say(progress, f"warning: symbolic link not created: {show(e['name'])} ({x.strerror})", sys.stderr)
                        warnings += 1
                        continue
                    if os.utime in os.supports_follow_symlinks:
                        os.utime(full(e["name"]), ns=(e["mtime"], e["mtime"]), follow_symlinks=False)
            if test:
                say(progress, f"OK: {len(entries)} entries verified (test only, nothing kept)" + (f", {warnings} warning(s)" if warnings else ""))
                return warnings
            # every file made, not only the chosen ones: a chosen hard link shares its
            # permissions and time with a target that may not be chosen
            for e in entries:
                if e["type"] == "file":
                    os.chmod(full(e["name"]), e["mode"] & 0o777)       # never setuid/setgid
                    os.utime(full(e["name"]), ns=(e["mtime"], e["mtime"]))
            for t in tops:
                os.rename(full(t), long_path(os.path.join(dest, t[len(prefix):])))
            # folders last and deepest first, so permissions and times stick
            for e in reversed(chosen):
                if e["type"] == "dir":
                    path = long_path(os.path.join(dest, e["name"][len(prefix):]))
                    os.utime(path, ns=(e["mtime"], e["mtime"]))
                    os.chmod(path, e["mode"] & 0o3777)
            say(progress, f"OK: {len(chosen)} entries extracted to {show(dest)} and verified" + (f", {warnings} warning(s)" if warnings else ""))
            return warnings
        finally:
            shutil.rmtree(long_path(stage, force=True), onerror=_force_remove) if os.name == "nt" else shutil.rmtree(stage, ignore_errors=True)


def entries(archive):
    """The archive's checked list of entries, read from its manifest alone."""
    with tarfile.open(archive, "r:") as tar:
        return read_manifest(tar)


def describe(archive):
    """Everything about an archive that a program may want, read from its manifest alone."""
    out, files, size, stored = [], 0, 0, 0
    for e in entries(archive):
        kind = e["type"]
        item = {"name": e["name"], "type": kind, "mode": e["mode"], "mtime_ns": e["mtime"]}
        if kind == "file":
            item.update(size=e["size"], sha256=e["sha256"],
                        method="duplicate" if "same_as" in e else e["group"])
            if "same_as" in e:
                item["same_as"] = e["same_as"]
            files += 1
            size += e["size"]
        elif kind in ("symlink", "hardlink"):
            item["target"] = e["target"]
        out.append(item)
    return {"archive": os.path.abspath(archive), "archive_bytes": os.path.getsize(archive), "format": "smpk",
            "version": 3, "entries": out, "files": files, "bytes": size}


def listing(archive, as_json=False):
    if as_json:
        print(json.dumps(describe(archive), ensure_ascii=False))
        return
    for e in entries(archive):
        kind = e["type"]
        note = f" -> {show(e['target'])}" if kind in ("symlink", "hardlink") else ""
        how = "duplicate" if "same_as" in e else e.get("group", kind)
        print(f"{e['mode']:04o} {e.get('size', 0):14} {show(how):10} {show(e['name'])}{note}")
    every = entries(archive)
    clashes = case_clashes(every)
    if clashes:
        print(f"note: {len(clashes)} set(s) of names differ only in capitals, for example "
              f"{' and '.join(show(n) for n in clashes[0][:2])}; Windows needs a case-sensitive folder for these",
              file=sys.stderr)
    longest = max((len(e["name"]) for e in every), default=0)
    if longest >= 200:
        print(f"note: the longest name inside the archive is {longest} characters", file=sys.stderr)


def identify(inputs):
    files = []
    for p in inputs:
        if os.path.isdir(p):
            for folder, dirs, names in os.walk(p):
                dirs.sort()
                files += [q for n in sorted(names) if os.path.isfile(q := os.path.join(folder, n)) and not os.path.islink(q)]
        else:
            files.append(p)
    failed = 0
    for path in files:
        r = subprocess.run([packer(), "identify", path], capture_output=True)
        for line in (r.stdout + r.stderr).decode(errors="replace").splitlines():
            if line:
                print(show(line))
        failed += r.returncode != 0
    if failed:
        raise Error(f"{failed} file(s) could not be read")
