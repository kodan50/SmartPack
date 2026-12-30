#!/usr/bin/env python3
"""windowscheck.py [--scan FOLDER] [--smartpack PATH]

Checks for things only a real Windows machine can show: long paths, folders that tell
names apart by capitals, and symbolic links. Each check says PASS, FAIL or SKIP and
why. Run it from the repository after compile.cmd:

    python src\\windowscheck.py
    python src\\windowscheck.py --scan "\\\\server\\share\\folder"     (a folder on a Linux share)

Some checks need an Administrator PowerShell and say so. Everything is made in a
temporary folder and removed afterwards. Also runs on Linux, where the Windows-only
checks are skipped.
"""
import argparse, json, os, platform, shutil, struct, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.realpath(__file__))
sys.path.insert(0, HERE)
import smpk  # noqa: E402

RESULTS = []


def report(name, outcome, detail=""):
    RESULTS.append((name, outcome))
    print(f"{outcome:5} {name}" + (f": {detail}" if detail else ""), flush=True)


def smartpack(*args):
    """Run the built command; returns (exit code, output)."""
    cmd = os.path.join(os.path.dirname(HERE), "build", "smartpack")
    if ARGS.smartpack:
        cmd = ARGS.smartpack
    r = subprocess.run([sys.executable, cmd, *args], capture_output=True, text=True, errors="replace",
                       **smpk.NO_WINDOW)
    return r.returncode, (r.stdout + r.stderr).strip()


def tail(text, n=6):
    return "\n      " + "\n      ".join(text.splitlines()[-n:]) if text else ""


def lp(path):
    return smpk.long_path(path, force=True)


def remove(path):
    shutil.rmtree(lp(path), onerror=smpk._force_remove) if os.name == "nt" else shutil.rmtree(path, ignore_errors=True)


def same_tree(a, b):
    """Whether two folders hold the same files with the same bytes (long paths allowed)."""
    def files(root):
        out = {}
        for folder, _, names in os.walk(lp(root)):
            for n in names:
                p = os.path.join(folder, n)
                out[os.path.relpath(p, lp(root))] = p
        return out
    fa, fb = files(a), files(b)
    if fa.keys() != fb.keys():
        return f"different files: {sorted(fa.keys() ^ fb.keys())[:3]}"
    for k in fa:
        with open(fa[k], "rb") as x, open(fb[k], "rb") as y:
            if x.read() != y.read():
                return f"different contents: {k}"
    return ""


def model_bytes():
    data = bytes(range(256)) * 64
    head = json.dumps({"w": {"dtype": "F16", "shape": [128, 64], "data_offsets": [0, len(data)]}}).encode()
    return struct.pack("<Q", len(head)) + head + data


# ------------------------------------------------------------------ the checks
def info():
    print(f"System: {platform.platform()}, Python {platform.python_version()}")
    if os.name == "nt":
        import ctypes, winreg
        admin = bool(ctypes.windll.shell32.IsUserAnAdmin())
        try:
            with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r"SYSTEM\CurrentControlSet\Control\FileSystem") as k:
                longs = winreg.QueryValueEx(k, "LongPathsEnabled")[0]
        except OSError:
            longs = "not set"
        print(f"Administrator: {admin}; LongPathsEnabled in the registry: {longs}; xz program: {shutil.which('xz') or 'none'}")
    print()


def check_long_paths():
    base = tempfile.mkdtemp(prefix="smpk-long-")
    try:
        deep = os.path.join(base, "tree")
        while len(deep) < 420:
            deep = os.path.join(deep, "folder-with-a-fairly-long-name-%02d" % (len(deep) % 97))
        os.makedirs(lp(deep))
        with open(lp(os.path.join(deep, "data.bin")), "wb") as f:
            f.write(os.urandom(300_000))
        with open(lp(os.path.join(deep, "model.safetensors")), "wb") as f:
            f.write(model_bytes())
        with open(lp(os.path.join(base, "tree", "short.txt")), "w") as f:
            f.write("a file near the top\n" * 100)
        archive, out = os.path.join(base, "long.smpk"), os.path.join(base, "out")
        for label, args in (("pack", ("c", archive, os.path.join(base, "tree"))), ("test", ("t", archive)),
                            ("extract", ("x", archive, out))):
            code, text = smartpack(*args)
            if code:
                return report("long paths", "FAIL", f"{label} failed with {code} ({len(deep)} characters deep){tail(text)}")
        problem = same_tree(os.path.join(base, "tree"), os.path.join(out, "tree"))
        report("long paths", "FAIL" if problem else "PASS", problem or f"packed, tested and extracted a path of {len(deep) + 16} characters")
    except Exception as x:
        report("long paths", "FAIL", f"{type(x).__name__}: {x}")
    finally:
        remove(base)


def enable_case(folder):
    r = subprocess.run(["fsutil", "file", "setCaseSensitiveInfo", folder, "enable"], capture_output=True, text=True)
    return r.returncode == 0, (r.stdout + r.stderr).strip()


def check_case():
    name = "case-sensitive folders"
    if os.name != "nt":
        return report(name, "SKIP", "only on Windows")
    base = tempfile.mkdtemp(prefix="smpk-case-")
    plain = tempfile.mkdtemp(prefix="smpk-plain-")
    try:
        ok, text = enable_case(base)
        if not ok:
            return report(name, "SKIP", f"fsutil could not mark a folder case-sensitive (run from an Administrator PowerShell?){tail(text, 3)}")
        src = os.path.join(base, "src")
        os.mkdir(src)
        inherited = smpk.folder_is_case_sensitive(src)
        if not inherited:
            enable_case(src)
        print(f"      a new folder inside a case-sensitive one {'IS' if inherited else 'is NOT'} case-sensitive itself")
        for letter in "xX":
            os.makedirs(os.path.join(src, letter, "inner"), exist_ok=True)
            with open(os.path.join(src, letter, "inner", "f.txt"), "w") as f:
                f.write("this is in " + letter)
        if sorted(os.listdir(src)) != ["X", "x"]:
            return report(name, "FAIL", f"could not make both x and X: {sorted(os.listdir(src))}")
        archive = os.path.join(base, "case.smpk")
        code, text = smartpack("c", archive, src)
        if code:
            return report(name, "FAIL", f"packing a folder holding x and X failed ({code}){tail(text)}")
        out = os.path.join(base, "out")
        os.mkdir(out)
        enable_case(out)
        code, text = smartpack("x", archive, out)
        if code:
            return report(name, "FAIL", f"extracting into a case-sensitive folder failed ({code}){tail(text)}")
        problem = same_tree(src, os.path.join(out, "src"))
        if problem:
            return report(name, "FAIL", "extracted, but " + problem)
        code, text = smartpack("x", archive, os.path.join(plain, "out"))
        left = os.listdir(plain)
        if code == 0:
            return report(name, "FAIL", "extracting into an ordinary folder should have refused, and did not")
        if "treats each set as one file" not in text or left:
            return report(name, "FAIL", f"refused, but not as expected (left behind: {left}){tail(text)}")
        report(name, "PASS", "packs x and X, extracts them into a case-sensitive folder, and refuses an ordinary one")
    except Exception as x:
        report(name, "FAIL", f"{type(x).__name__}: {x}")
    finally:
        remove(base)
        remove(plain)


def check_links():
    base = tempfile.mkdtemp(prefix="smpk-link-")
    name = "symbolic links"
    try:
        src = os.path.join(base, "src")
        os.mkdir(src)
        with open(os.path.join(src, "target.txt"), "w") as f:
            f.write("the original\n")
        try:
            os.symlink("target.txt", os.path.join(src, "link.txt"))
            can = True
        except (OSError, NotImplementedError):
            can = False
        if not can:
            return report(name, "SKIP", "this account cannot create symbolic links (needs Administrator or Developer Mode); "
                                        "run again from an Administrator PowerShell to test them")
        archive, out = os.path.join(base, "l.smpk"), os.path.join(base, "out")
        for args in (("c", archive, src), ("x", archive, out)):
            code, text = smartpack(*args)
            if code:
                return report(name, "FAIL", f"{args[0]} failed ({code}){tail(text)}")
        link = os.path.join(out, "src", "link.txt")
        report(name, "PASS" if os.path.islink(link) and os.readlink(link) == "target.txt" else "FAIL",
               "a link is restored as a link" if os.path.islink(link) else "the link came back as something else")
    except Exception as x:
        report(name, "FAIL", f"{type(x).__name__}: {x}")
    finally:
        remove(base)


def check_scan(path):
    base = tempfile.mkdtemp(prefix="smpk-scan-")
    try:
        code, text = smartpack("c", os.path.join(base, "scan.smpk"), path)
        print(f"INFO  scanning {path}: " + ("packed without trouble" if code == 0 else f"stopped ({code})") + tail(text))
    finally:
        remove(base)


ARGS = None


def main():
    global ARGS
    ap = argparse.ArgumentParser(description="Checks that need a real Windows machine.")
    ap.add_argument("--scan", metavar="FOLDER", help="also try packing this folder (for example on a Linux share)")
    ap.add_argument("--smartpack", metavar="PATH", help="the smartpack script (default: build/smartpack)")
    ARGS = ap.parse_args()
    info()
    check_long_paths()
    check_case()
    check_links()
    if ARGS.scan:
        check_scan(ARGS.scan)
    bad = [n for n, o in RESULTS if o == "FAIL"]
    print(f"\n{len(RESULTS) - len(bad)} of {len(RESULTS)} did not fail" + (f"; FAILED: {', '.join(bad)}" if bad else ""))
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
