#!/usr/bin/env python3
"""Build self-test, shared by compile.sh and compile.ps1.

  selftest.py FOLDER     FOLDER holds the freshly built smartpack, smpk.py and tensorpack

Packs a small folder (a text file and one tiny model of each format), tests the
archive, lists it, extracts it and compares. Exits 0 if all is well.
"""
import json, os, pickle, shutil, struct, subprocess, sys, tempfile, types, zipfile


def check_preflight(folder):
    """The pre-extraction check, on made-up entries (so it needs no Windows)."""
    sys.path.insert(0, folder)
    import smpk
    f = lambda n, t="file": {"name": n, "type": t, "size": 10}
    names = [f("a/x/p"), f("a/X/p"), f("a/" + "d" * 300), f("CON.txt")]
    notes, _ = smpk.preflight(names, "out", windows=True, case_ok=False, free=10**12)
    stops = [t for blocks, t in notes if blocks]
    if len(stops) != 2 or not any("capitals" in t for t in stops):
        sys.exit(f"preflight should stop on a bad name and on names differing in capitals: {notes}")
    notes, kept = smpk.preflight(names[:3], "out", windows=True, case_ok=True, free=10**12)
    if not kept or any(blocks for blocks, t in notes) or not any("long-path" in t for _, t in notes):
        sys.exit(f"preflight should allow capitals in a case-sensitive folder and note the long path: {notes}")
    if smpk.preflight(names, "out", windows=False, free=10**12)[0]:
        sys.exit("preflight should say nothing about Windows rules elsewhere")
    if not smpk.preflight(names, "out", windows=False, free=5)[0]:
        sys.exit("preflight should say when the free space is too small")


def check_recovery(folder, exe, work, run):
    """Recovery data: damage and repair, renewal by `a`, refusals. Skipped without par2."""
    import random
    sys.path.insert(0, folder)
    import recovery
    if not recovery.program():
        print("recovery data not tested: par2 was not found")
        return
    random.seed(2)
    here = os.path.join(work, "recovery [1]")           # a space and brackets in the path
    os.mkdir(here)
    path = lambda name: os.path.join(here, name)
    for name in ("first", "second"):
        with open(path(name), "wb") as f:
            f.write(random.getrandbits(8 << 20).to_bytes(1 << 20, "little"))
    archive = path("my backup.smpk")
    read = lambda p: open(p, "rb").read()
    call = lambda *args: subprocess.run([sys.executable, exe, *args], capture_output=True, text=True, errors="replace")

    def damage(length):
        with open(archive, "r+b") as f:
            f.seek(os.path.getsize(archive) // 2)
            data = f.read(length)
            f.seek(-len(data), 1)
            f.write(bytes(b ^ 0xff for b in data))

    def expect(code, *args):
        r = call(*args)
        if r.returncode != code:
            sys.exit(f"smartpack {args} should exit {code}, not {r.returncode}:\n{r.stdout}{r.stderr}")

    run("c", archive, path("first"), "--recovery", "10")
    good = read(archive)
    if not recovery.files(archive) or recovery.describe(archive) != (len(good), 10):
        sys.exit(f"c --recovery made no usable recovery data: {recovery.files(archive)}")
    run("t", archive)
    damage(2000)
    expect(4, "t", archive)
    expect(4, "a", archive, path("second"))             # must not renew recovery data from a damaged file
    expect(4, "protect", archive)
    run("repair", archive)
    if read(archive) != good:
        sys.exit("repair did not restore the archive")
    run("a", archive, path("second"))                   # renews at the same percentage
    if recovery.describe(archive) != (os.path.getsize(archive), 10):
        sys.exit(f"a did not renew the recovery data: {recovery.describe(archive)}")
    damage(os.path.getsize(archive) // 2)
    expect(4, "t", archive)
    expect(4, "repair", archive)                        # far more than 10% is damaged
    for f in recovery.files(archive):
        os.remove(f)
    with open(archive, "wb") as f:
        f.write(good)
    run("protect", archive)
    if recovery.describe(archive) != (len(good), 5):
        sys.exit(f"protect should make 5%: {recovery.describe(archive)}")
    with open(archive, "ab") as f:
        f.write(b"\0" * 4096)                           # grown since: the recovery data is out of date
    longer = read(archive)
    expect(4, "repair", archive)
    if read(archive) != longer:
        sys.exit("repair from out-of-date recovery data must change nothing")


def check_add(folder, exe, work, run):
    """Adding to an archive: hints, exact copies, ordinary files, refusals, an interrupted run."""
    import random
    random.seed(1)
    here = os.path.join(work, "add")
    os.mkdir(here)
    path = lambda name: os.path.join(here, name)

    def model(name, tensors):
        table, at = {}, 0
        for key, data in tensors.items():
            table[key] = {"dtype": "F16", "shape": [len(data) // 256, 128], "data_offsets": [at, at + len(data)]}
            at += len(data)
        head = json.dumps(table).encode()
        with open(path(name), "wb") as f:
            f.write(struct.pack("<Q", len(head)) + head + b"".join(tensors.values()))

    # weights near 1.0 whose low bits are noise, and a relative that differs in the last bits
    base = {k: b"".join(struct.pack("<H", 0x3c00 + random.getrandbits(10)) for _ in range(1 << 20)) for k in "abc"}
    near = {k: bytes(b ^ (random.getrandbits(1) if i % 2 == 0 else 0) for i, b in enumerate(v)) for k, v in base.items()}
    near["c"] = base["c"]                               # one tensor is an exact copy
    model("base.safetensors", base)
    model("near.safetensors", near)
    shutil.copyfile(path("near.safetensors"), path("twin.safetensors"))
    with open(path("words"), "w") as f:
        f.write("some words\n" * 1000)
    names = lambda archive: [e["name"] for e in json.loads(run("l", archive, "--json"))["entries"]]

    model("other.safetensors", {"z": base["a"][::-1]})
    found = json.loads(run("plan", here, "--json"))
    family = found["families"][0] if found["families"] else {"members": []}
    if len(found["families"]) != 1 or len(family["members"]) != 2 or len(found["loners"]) != 1 or found["skipped"] != 1:
        sys.exit(f"plan should find one family of three, one loner and one other file: {found}")

    archive = path("grow.smpk")
    run("c", archive, path("base.safetensors"))
    before = os.path.getsize(archive)
    old = open(archive, "rb").read()
    run("a", archive, path("near.safetensors"))
    if os.path.getsize(archive) - before > 0.4 * os.path.getsize(path("near.safetensors")):
        sys.exit("an added model took no hints from its relative in the archive")
    grown = open(archive, "rb").read()
    first = next(i for i in range(0, len(old), 512) if old[i:i + 512] != grown[i:i + 512])
    run("a", archive, path("twin.safetensors"), path("words"))
    done = json.loads(run("a", archive, path("words"), "--json"))
    if done["added"]:
        sys.exit(f"a file already in the archive was added again: {done}")
    run("t", archive)
    out = path("out")
    run("x", archive, out)
    for name in ("base.safetensors", "near.safetensors", "twin.safetensors", "words"):
        if open(path(name), "rb").read() != open(os.path.join(out, name), "rb").read():
            sys.exit(f"{name} did not come back identical from an archive that was added to")

    # the first new header is written last: without it, the old archive is all there is
    with open(path("cut.smpk"), "wb") as f:
        f.write(grown[:first] + bytes(512) + grown[first + 512:])
    if names(path("cut.smpk")) != ["base.safetensors"]:
        sys.exit("an interrupted addition should leave the old archive")
    run("t", path("cut.smpk"))
    run("a", path("cut.smpk"), path("near.safetensors"))
    run("t", path("cut.smpk"))

    with open(path("words"), "a") as f:
        f.write("changed")
    size = os.path.getsize(archive)
    r = subprocess.run([sys.executable, exe, "a", archive, path("words")], capture_output=True)
    if r.returncode != 5 or os.path.getsize(archive) != size:
        sys.exit(f"adding a different file of the same name should exit 5 and change nothing: {r.returncode}")

    run("c", path("plain.smpk"), path("words"))         # an archive without models gets its first one
    run("a", path("plain.smpk"), path("base.safetensors"))
    run("t", path("plain.smpk"))


def main(folder):
    check_preflight(folder)
    exe = os.path.join(folder, "smartpack")
    with tempfile.TemporaryDirectory(prefix=".selftest-", dir=folder) as work:
        sample = os.path.join(work, "sample")
        os.mkdir(sample)
        shutil.copyfile(os.path.abspath(__file__), os.path.join(sample, "text"))
        data = bytes(range(256)) * 32
        head = json.dumps({"w": {"dtype": "F16", "shape": [64, 64], "data_offsets": [0, len(data)]}}).encode()
        with open(os.path.join(sample, "model.safetensors"), "wb") as f:
            f.write(struct.pack("<Q", len(head)) + head + data)
        head = b"GGUF" + struct.pack("<IQQQ1sIQQIQ", 3, 1, 0, 1, b"w", 2, 64, 64, 1, 0)
        with open(os.path.join(sample, "model.gguf"), "wb") as f:
            f.write(head + bytes(-len(head) % 32) + data[::-1])

        # a PyTorch checkpoint as torch.save writes it: stored zip entries and a pickle
        # whose persistent ids name the storages. Built by hand, so torch is not needed.
        torch = types.ModuleType("torch")
        torch.FloatStorage = type("FloatStorage", (), {"__module__": "torch"})
        sys.modules["torch"] = torch

        class Pickler(pickle.Pickler):
            def persistent_id(self, obj):
                return obj if isinstance(obj, tuple) and obj and obj[0] == "storage" else None

        import io
        buffer = io.BytesIO()
        Pickler(buffer, protocol=2).dump({"w": ("storage", torch.FloatStorage, "0", "cpu", 1024)})
        with zipfile.ZipFile(os.path.join(sample, "model.pt"), "w", zipfile.ZIP_STORED) as z:
            z.writestr("model/data.pkl", buffer.getvalue())
            z.writestr("model/data/0", struct.pack("<1024f", *[0.01 * ((i * 7) % 13 - 6) for i in range(1024)]))
        del sys.modules["torch"]

        def run(*args):
            r = subprocess.run([sys.executable, exe, *args], capture_output=True, text=True, errors="replace")
            if r.returncode:
                sys.exit(f"smartpack {args[0]} failed:\n{r.stdout}{r.stderr}")
            return r.stdout

        archive = os.path.join(work, "test.smpk")
        run("c", archive, sample)
        run("t", archive)
        models = [line for line in run("l", archive).splitlines() if " models " in line]
        if len(models) != 3:
            sys.exit(f"expected 3 model files in the archive, found {len(models)}")
        listed = json.loads(run("l", archive, "--json"))
        if listed["files"] < 4 or {e["name"] for e in listed["entries"]} < {"sample/text"}:
            sys.exit(f"l --json listed something unexpected: {listed}")
        done = json.loads(run("t", archive, "--json"))
        if not done["ok"] or done["exit"] != 0:
            sys.exit(f"t --json said {done}")
        missing = subprocess.run([sys.executable, exe, "l", os.path.join(work, "nope.smpk"), "--json"],
                                 capture_output=True, text=True, errors="replace")
        if missing.returncode != 3 or json.loads(missing.stdout)["exit"] != 3:
            sys.exit(f"a missing archive should exit 3 with JSON: {missing.returncode} {missing.stdout}")
        out = os.path.join(work, "out")
        run("x", archive, out)
        for name in ("text", "model.safetensors", "model.gguf", "model.pt"):
            a, b = os.path.join(sample, name), os.path.join(out, "sample", name)
            if open(a, "rb").read() != open(b, "rb").read():
                sys.exit(f"{name} did not come back identical")
        one = os.path.join(work, "one")
        run("x", archive, one, "--only", "sample/model.gguf")
        if os.listdir(one) != ["model.gguf"] or open(os.path.join(one, "model.gguf"), "rb").read() != \
                open(os.path.join(sample, "model.gguf"), "rb").read():
            sys.exit("x --only should write exactly the file asked for")
        for extra, code in ((["--only", "sample/nothing"], 6), (["--only", "sample/text", "--only", "other/x"], 64)):
            refused = subprocess.run([sys.executable, os.path.join(folder, "smartpack"), "x", archive,
                                      os.path.join(work, "no"), *extra], capture_output=True)
            if refused.returncode != code or os.path.exists(os.path.join(work, "no", "text")):
                sys.exit(f"x {extra} should exit {code}, not {refused.returncode}")
        check_add(folder, exe, work, run)
        check_recovery(folder, exe, work, run)


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    main(sys.argv[1])
