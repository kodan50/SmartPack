"""Recovery data: PAR2 files beside an archive, made and used by the `par2` program.

ARCHIVE.smpk.par2 is the index and ARCHIVE.smpk.vol*.par2 hold the recovery blocks. They
describe the archive as it was when they were made, so every change to it needs new ones.
par2 is a separate program (par2cmdline or par2cmdline-turbo, GPL-2.0).
"""
import math, os, re, struct, subprocess, sys, tempfile

from smpk import NO_WINDOW, Error, long_path, say, show

HOW_TO_GET = ("par2 was not found. Run compile.ps1 (Windows) or compile.sh (Linux) again, put par2 on PATH, "
              "or set SMARTPACK_PAR2 to it")


def program():
    """The par2 to run, or None. The current folder is never searched."""
    name = "par2.exe" if os.name == "nt" else "par2"
    given = os.environ.get("SMARTPACK_PAR2")
    if given:
        return os.path.abspath(given) if os.path.isfile(given) else None
    folders = [os.path.dirname(os.path.realpath(__file__))] + os.environ.get("PATH", "").split(os.pathsep)
    for folder in folders:
        path = os.path.join(folder, name)
        if os.path.isabs(folder) and os.path.isfile(path) and os.access(path, os.X_OK):
            return path
    return None


def need():
    path = program()
    if not path:
        raise Error(HOW_TO_GET)
    return path


def files(archive):
    """The recovery files of an archive, the index first. Empty if it has no index."""
    archive = os.path.abspath(archive)
    folder, name = os.path.split(archive)
    volume = re.compile(re.escape(name) + r"\.vol\d+\+\d+\.par2$", re.IGNORECASE if os.name == "nt" else 0)
    index = archive + ".par2"
    if not os.path.isfile(index):
        return []
    return [index] + sorted(os.path.join(folder, n) for n in os.listdir(folder) if volume.match(n))


def describe(archive):
    """(size the recovery data was made for, its percentage), read from the files."""
    found = files(archive)
    with open(found[0], "rb") as f:
        data = f.read()
    block = size = None
    at = data.find(b"PAR2\0PKT")
    while at >= 0 and at + 64 <= len(data):
        length = struct.unpack_from("<Q", data, at + 8)[0]
        kind = data[at + 48:at + 64]
        if kind == b"PAR 2.0\0Main\0\0\0\0" and at + 72 <= len(data):
            block = struct.unpack_from("<Q", data, at + 64)[0]
        elif kind == b"PAR 2.0\0FileDesc" and at + 120 <= len(data):
            size = struct.unpack_from("<Q", data, at + 112)[0]
        at = data.find(b"PAR2\0PKT", at + max(length, 8))
    if not block or size is None:
        raise Error(f"cannot read the recovery index {show(found[0])}", 4)
    blocks = sum(int(re.search(r"\+(\d+)\.par2$", n, re.IGNORECASE).group(1)) for n in found[1:])
    return size, max(1, min(100, round(100 * blocks / max(1, math.ceil(size / block)))))


def stale(archive):
    """The archive has grown since its recovery data was made: an add that did not get to renew it."""
    return os.path.getsize(archive) > describe(archive)[0]


def run(*args):
    """par2's own messages and progress go to standard error. Returns its exit status."""
    sys.stderr.flush()
    return subprocess.run([need(), *args], stdout=sys.stderr, stdin=subprocess.DEVNULL, **NO_WINDOW).returncode


def check(archive):
    """"intact", "repairable" or "lost". Reads the whole archive."""
    archive = os.path.abspath(archive)
    code = run("v", "-q", "-B" + os.path.dirname(archive), "--", archive + ".par2")
    if code in (0, 1, 2):
        return ("intact", "repairable", "lost")[code]
    raise Error(f"par2 could not check the archive (its exit status was {code})")


def refuse_damaged(archive):
    """Before anything changes the archive or replaces its recovery data."""
    if stale(archive):
        raise Error("the recovery data is older than the archive (was an add interrupted?). Run `smartpack t`, "
                    "and if it passes, `smartpack protect`. Nothing was changed", 4)
    state = check(archive)
    if state != "intact":
        raise Error("the archive is damaged" + (": run `smartpack repair` first" if state == "repairable" else
                    ", beyond what its recovery data can repair") + ". Nothing was changed", 4)


def create(archive, percent, progress=None):
    """Make new recovery data, then replace any old set with it."""
    archive = os.path.abspath(archive)
    folder, name = os.path.split(archive)
    say(progress, f"making {percent}% recovery data...")
    with tempfile.TemporaryDirectory(prefix=".smpk-par2-", dir=folder) as work:
        code = run("c", "-q", f"-r{percent}", "-B" + folder, "--", os.path.join(work, name), archive)
        made = sorted(os.listdir(work))
        if code or name + ".par2" not in made:
            raise Error(f"par2 could not make the recovery data (its exit status was {code})")
        for old in files(archive):
            os.remove(old)
        for new in sorted(made, key=lambda n: n == name + ".par2"):     # the index last: it marks a whole set
            os.replace(os.path.join(work, new), os.path.join(folder, new))
    size = sum(os.path.getsize(f) for f in files(archive))
    say(progress, f"recovery data: {size} bytes in {len(files(archive))} file(s) beside the archive")
    return size


def repair(archive, progress=None):
    """Returns the name the damaged file was kept under, or None if nothing needed repair."""
    archive = os.path.abspath(archive)
    if not files(archive):
        raise Error("this archive has no recovery data", 4)
    present = os.path.exists(archive)
    if present and stale(archive):
        raise Error("the recovery data is older than the archive, so repairing from it would lose what was "
                    "added since. Nothing was changed", 4)
    state = check(archive)
    if state == "intact":
        say(progress, "the archive is intact")
        return None
    if state == "lost":
        raise Error("too much is damaged for the recovery data to repair. Nothing was changed", 4)
    before = set(os.listdir(os.path.dirname(archive)))
    say(progress, "repairing...")
    code = run("r", "-q", "-B" + os.path.dirname(archive), "--", archive + ".par2")
    if code:
        raise Error(f"par2 could not repair the archive (its exit status was {code})", 4)
    name = os.path.basename(archive)
    kept = sorted(n for n in set(os.listdir(os.path.dirname(archive))) - before if n.startswith(name + "."))
    say(progress, "repaired" + (f"; the damaged file is kept as {show(kept[0])}" if kept else ""))
    return os.path.join(os.path.dirname(archive), kept[0]) if kept else None
