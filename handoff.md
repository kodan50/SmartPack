# Handoff: SmartPack

Updated 2026-12-10. The model folders were renamed from MusicLLM, VideoLLM and ImageLLM to MusicGen, VideoGen and ImageGen; measurements below used the old names.

## What it is

A lossless archiver, used like `tar`, that writes one `.smpk` file from files and
folders and picks a method by content. Model files (GGUF, safetensors) get a
custom compressor; everything else uses generic tools. Read `README.md` for use.

It began with the question of how to shrink the model files in
`MusicGen/cache/models` (about 13.4 GB) without losing a bit. The goal now is to
compress unusual file formats that ordinary tools handle poorly, adding a module
when one turns up with no good mainstream option.

## Format settled, one-file extraction (2026-12-27)

The owner sees no need for format changes, adding included, unless a major bug turns up: after
much testing and trying other methods, this looks like the best that can be done. Ideas under "Measured, not built" and "Possible
next steps" were never built; they are not planned work.

`x --only NAME` exposes the selection the window already used. Tested on Windows by the
self-test and by taking one 2 GB checkpoint out of an archive it had been added to.
Not tested on Linux.

## Recovery data (2026-12-27)

`src/recovery.py` runs `par2` as a separate program (GPL-2.0, not part of this
repository). PAR2 files sit beside the archive, not inside it, because they describe
the finished file and every `a` changes it. The percentage and the size they were
made for are read back from the PAR2 files; nothing is stored in the `.smpk`.
Rules: never rebuild recovery data from an archive that fails its check, never
repair from recovery data older than the archive, remove the old set only after the
new one exists. `par2` is looked for in `SMARTPACK_PAR2`, beside the script and on
`PATH`, never in the current folder. Windows builds get par2cmdline-turbo 1.5.0,
pinned by SHA-256 in `compile.ps1`.

Tested on Windows 10 (MSVC build): the self-test (`check_recovery`: damage, repair,
refusals, renewal by `a`, too much damage, out-of-date data, spaces and brackets in
the path). Real models: 2.36 GB archive with a space and `ü` in its name, 5% gave
119 MB; 20 MB plus two small spots overwritten, `t` and `a` refused it, `repair`
restored it byte for byte (15 s).

Not tested: Linux (including the `compile.sh` change), network shares, archives of
tens of GB, a killed `repair` or `protect`.

## Adding to an archive (merged from `append`, 2026-12-27)

- **Nothing old is rewritten.** New tar members and a newer manifest go after the last
  member; readers take the last member of a name, so `smpk.py` and the window needed no
  change to read these archives. Earlier builds refuse them.
- **Commit.** The first new tar header is written last. Until then a reader meets zeros
  there and sees the old archive. Whatever a killed run leaves behind is written over next time.
- **Models** (`src/append.hpp`): the new `models.tpak` begins with `TPAKMORE` and the
  distance back to the first one. `tensorpack` widens the slice to begin there, so new files
  can use old data as copies or hints; the index at the end covers everything.
- **Notes** (`src/notes.hpp`), written by `c` and `a`, listed at the end of the index: every
  tensor's name, place and SHA-256, and up to 64 samples of 32 KB for each file (never over
  1% of it). Exact copies are found from the hashes and the best base from the samples,
  with no decoding. An archive without notes is decoded once, by the first `a`.
- **Bases.** `a` takes hints only from files that take none themselves, so a restore decodes
  at most one other model in full (plus any tensors stored as copies). Only a base that is
  needed is decoded, once a run. A new file becomes a base if that saves more overall.
- **Checking.** New models are decoded and compared before the commit; this needs temporary
  space for them beside the archive.
- Other files go into a new `more-N.tar.xz`, all with plain `xz`.

### Measured (Linux, 2 cores, 2026-12-25)

Four real SD 1.5 models (SD 1.5, DreamShaper 7 and 8, AbsoluteReality), F16, cut to about
456 MB each (text encoder, VAE, every fourth UNet tensor), 1,823 MB together. In MB:

| | |
|---|---|
| Four separate `.tpak` | 1,536 |
| `c` with all four | 864 |
| `c` with DreamShaper 8 and 7, then two `a` runs | 868 |
| `c` with SD 1.5, then the other three in one `a` | 1,001 |

The last row is the weak spot: SD 1.5 is a poor base for the others, and replacing it did
not pay for three models. `smartpack plan` (below) names the best one to start with.

Full size: SDXL base's UNet (5,135 MB) packed to 4,333 MB, and adding DreamShaper XL's (also
5,135 MB) took 2,188 MB more, 11 minutes and at most 0.7 GB of memory. Packing the base alone
took 3 minutes. An add decodes the base twice: to pack, then to check.

### Before packing: `smartpack plan PATH...`

Names the related models under the paths, the best base for each family and estimated sizes;
`--json` gives the same. Writes nothing, and reads each file's table and up to 96 samples of
64 KB (`src/plan.hpp`). Tensors are picked by chance in proportion to size. (A first version
favoured the largest tensors and put DreamShaper XL at 1.2 GB, since most of what it shares
unchanged with SDXL base is in those.) Hard links count once. With more than 12 models, all
pairs are compared roughly and four bases a family in full.

| Estimated and real, MB | Estimate | Real |
|---|---|---|
| The four SD 1.5 models, best base (DreamShaper 8) | 884 | 861 |
| The same, worst base (SD 1.5) | about 1,000 | 993 |
| DreamShaper XL on SDXL base | about 2,300 | 2,188 |
| RealVisXL 4 on SDXL base | about 2,500 | 2,357 |

Eight models of two families took 10 s; 112 synthetic mixtures of one family 2 min 44 s (2
cores, before the sampling change). It uses about 6 MB of memory a model. Only F16 can use
hints, so models of other types are related only through identical tensors.

### Tested

- `compile.sh` with the self-test, which now covers adding; the same under the address,
  undefined-behaviour and thread checkers.
- An archive made by the previous build, added to twice, then `t`.
- 14 additions killed at random moments (7 with SIGKILL): the archive passed `t` every time
  and adding again worked.
- Windows 10, MSVC 19.44 (2026-12-27): `compile.ps1` built it and passed the self-test.
  `c` of two models (DreamShaper 8 and the SDXL VAE), then `a` of RealVisXL: 47 s and
  100 s. Adding a file already in skipped it; a different file of the same name gave
  exit 5 and left the archive unchanged. An `a` killed with `taskkill /F` passed `t`
  and adding again worked. All four files extracted identical to the originals
  (9.74 GB packed to 6.95 GB).
- Not tested: a real power cut, adding on network shares, how much the notes slow `c`,
  adding closely related models on Windows outside the self-test.

## Memory use (2026-12-23)

`NOTE-low-ram-mode.md` reported `tensorpack` passing 18 GB on 40 GB of checkpoints.
Cause: every input stays memory-mapped and pages already read were never released
(private memory peaked at 344 MB). `Map::release` (`src/platform.hpp`;
`VirtualUnlock` on Windows, `madvise(MADV_DONTNEED)` elsewhere) now drops them after
use in `pack` and `unpack`. Always on; no option.

Measured on six synthetic 1.5 GB F16 safetensors (9.7 GB, with duplicates and
related files), msys2 `g++ -O3`, 8 threads, one run each. Peak working set and time:

| | before | after |
|---|---|---|
| `c` | 9.3 GB, 143 s | 2.5 GB, 151 s |
| `t` | 13.9 GB, 159 s | 2.8 GB, 123 s |

Archives were byte-identical. `compile.ps1` (which picked MSVC 19.44 on this PC)
built it and passed the self-test; with that build, a 604 MB set extracted whole and
single files (`m2`, `m5`) matched.

**Real collection (2026-12-23, MSVC build):** 119 files of checkpoints, 151.7 GB to
87.2 GB (57.50%), 148 entries, all verified by `t`; 8 threads, 31.6 GB RAM, source on
one hard drive, archive on another. `c` 5 h 53 min (about 1 h reading first, 28 min
writing the `.smpk` at the end), `t` 49 min. Peak working set of the whole run: `c`
1.2 GB, `t` 0.3 GB, sampled every 10 s. Packing was limited by the source drive (at
one check 100% busy, 11 MB/s, 0.6 of 8 cores); see the disk-order item in `TO-DO.md`.
Not tested: extracting this set to disk, Linux.

Still open from the note: memory use in the log per phase; `.smpk-*` scratch folders
left after a force-kill. Without an `xz` program, `ParallelXz` can still use about
900 MB per thread on large non-model groups.

## Windows hand-over (2026-12-12): start here if you are a Claude session on Windows

The Linux side wrote this on a Linux machine with no Windows to test on. You are on
the Windows machine. **Your job: build, run the check script, report what really
happens, and fix what fails.** Clone the repository, then `compile.cmd` (see
`README.md`), then `python src\windowscheck.py`. Read `CLAUDE.md` first; its rules
apply (private repository, never commit models, archives, `build\` or `fulltest*`,
codec IDs are permanent). Old archives need not stay readable. Commit your fixes
with a clear message, update this file, and push.

**What was added and is untested on Windows** (Linux behaviour was checked and is unchanged):

1. *Long paths.* `smpk.long_path(path, force=False)` turns a path of 240 characters
   or more into `\\?\C:\...` (or `\\?\UNC\server\share\...`). Used in `scan`
   (`os.scandir`, `os.stat`, `os.readlink`, and the stored file path), and in
   `extract` (`full()`, the final renames and folder times, `rmtree`). The stage
   folder is passed to `tensorpack x` always in that form. In C++, `P()` in
   `src/platform.hpp` leaves such a path with only backslashes, and `under(root, name)`
   joins a stored name (which has `/`) with `make_preferred()`. Unknown: whether a
   *mapped drive* (`Z:`) works with the `\\?\Z:\` form, and whether `std::filesystem`
   in your compiler (MSVC or MinGW) accepts it everywhere `tensorpack` uses it.
2. *Case-sensitive folders.* Extraction used to refuse any archive holding names that
   differ only in capitals. Now, if there is such a clash, `smpk.case_sensitive_under(dest)`
   *tries* it: it makes two folders down inside the destination (or its nearest
   existing parent) and creates `a` and `A`. If both exist the clash is allowed and
   `SMARTPACK_CASE_SENSITIVE=1` is set so `tensorpack` skips its own check too.
   Unknown: whether folders created inside a folder marked with
   `fsutil file setCaseSensitiveInfo` inherit the setting (the check script reports it),
   and whether Python's and `tensorpack`'s file calls honour it.
3. *Reading a folder with such names* (for example a Linux share mapped as `Z:`):
   `scan` raises a message when two siblings differ only in capitals, unless
   `fsutil file queryCaseSensitiveInfo` says the folder is case-sensitive. This is the
   failure that stopped the first run (`terminfo\x` and `terminfo\X` in the
   `GenerativeWorkbench` cache; Windows listed `x` and got `X`'s contents). Unknown:
   what `fsutil` says for a network folder, and whether the message appears where
   the failure used to (try `--scan` on the share).
4. *Symbolic links* are still left out without Administrator or Developer Mode, never
   replaced by copies; the message now says why.

**Check script:** `python src\windowscheck.py` (long paths; case-sensitive folders,
needs an Administrator PowerShell; symbolic links; `--scan FOLDER` for a folder on a
share). It prints PASS, FAIL or SKIP with the reason. Run it in a normal PowerShell and
again in an Administrator one. Anything FAIL is yours to diagnose; `build\smartpack`
writes `ARCHIVE.smpk.log` beside each archive, which usually names the step and file.

**Facts about the owner's setup:** the Linux server shares `share` with Samba
(`case sensitive = Auto`); the Windows PC maps it as `Z:` and has about 24 cores. A
GUI run there (New archive on `Z:\projects\GenerativeWorkbench`) failed with
`[Errno 2] No such file or directory: ...\terminfo\x\X-hpterm`. That folder is
big (96 GB); do not pack it as a test. Use `--scan` on a small folder holding `x`
and `X` instead.

**Answer (Windows session, 2026-12-12), steps 1-3:** C: and E: are both NTFS. On a new
folder `C:\casetest`, `fsutil file setCaseSensitiveInfo ... enable` printed "The request is
not supported" (exit 1) and `queryCaseSensitiveInfo` said "disabled". The optional feature
`Microsoft-Windows-Subsystem-Linux` is **Disabled**, which fits the Linux side's guess;
nothing was installed and nothing restarted. Installing it (`Enable-WindowsOptionalFeature
-Online -FeatureName Microsoft-Windows-Subsystem-Linux`) needs Administrator and a restart;
asked the owner, not done. Not tested: that enabling it makes `setCaseSensitiveInfo` work.
Oddity: PowerShell's `IsInRole(Administrator)` said False in this tool's shell, while
Python's `IsUserAnAdmin()` said 1 and `windowscheck.py` reported Administrator: True.
Step 4: `C:\casetest` (empty, never enabled) could not be removed from this session, the
shell blocks deleting it; the owner can delete it. Step 5 (`--scan` on `Z:`) waits for the
owner to say which small folder with `x` and `X` to use.

**Step 5 (Windows session, 2026-12-12):** `Z:\projects\SmartPack\test-case` does not
exist (the share showed no such folder), so I used a real small one: `terminfo` under
`Z:\projects\GenerativeWorkbench\ImageGen\cache\python\cpython-3.12.8-linux-x86_64-gnu\share\`
(2,492 files, 2.9 MB, holds `x` and `X`; Windows lists both). `fsutil file
queryCaseSensitiveInfo` on it says "A local NTFS volume is required for this operation", so
a share can never be marked case-sensitive. `python src\windowscheck.py --scan` on it stops
immediately with the "Windows cannot tell ... apart" message, no archive made, no
`[Errno 2]`, which is the failure the first run hit. The message gives two pieces of advice,
"run SmartPack on the machine that holds them" (right for a share) and "`fsutil ... enable`
if on local NTFS" (does not apply to a share); each is labelled with its case, so the
wording stands. It names the first clashing pair it meets (`A` and `a`, not `x`/`X`); a
first note here that it named the wrong pair was a mistake. (`test-case` in the owner's
request was a CLI autocomplete, not a real folder.)

**`--json` and exit status (2026-12-15), for `proposal.md` phases 1-2:** `c`, `x`, `t`, `l`
take `--json` (one object on stdout; progress stays on stderr); `smpk.Error` carries an
exit `code`. Table in `README.md`: 0 done, 1 other, 2 warnings, 3 unusable archive, 4
damaged data, 5 conflict, 6 name not in archive, 7 interrupted, 64 usage (argparse used 2,
which clashed with "warnings"). Tested on Windows with tiny archives: every code except 6
(no way to name an entry from the command line yet; `x --only` is in `TO-DO.md`), including
a flipped byte (exit 4). `selftest.py` covers `l --json`, `t --json` and exit 3. Not
tested on Linux or in the window. `TO-DO.md` now has the integration list and, from the
2026-12-14 measurements, the disk-order and double-read speed-ups: 21 GB of models took
736 s from the hard drives and 113 s from NVMe (not changed yet). Owner asked that tests
not write to the SSDs: use `E:` (hard drives) for scratch files.

**Case sensitivity confirmed (2026-12-12, after the owner enabled the WSL feature and
rebooted):** `fsutil file setCaseSensitiveInfo` now works on Windows 10 19045 (no Linux
distribution installed). New folders inside a case-sensitive one inherit the setting.
`windowscheck.py` is 3 of 3 PASS (its expected refusal text was updated for the
pre-check). A real `x` and `X` pair packed on Windows from a case-sensitive folder;
extracting to an ordinary folder stopped with nothing created, and extracting to a
case-sensitive folder gave both files with their own contents. So the "cannot test a real
clash" and "`fsutil` not supported" notes below are settled. A first attempt before the
reboot failed: the feature showed Enabled but `lxcore.sys` and `lxss.sys` were not yet
there. `C:\casetest` (empty) is left over for the owner to delete.

**Pre-extraction check (2026-12-12, at the owner's request):** `smpk.preflight(entries, dest)`
runs at the start of `extract` (command, window and `t`), before anything is written, and
reads only the manifest. On Windows rules it *stops* for names Windows cannot create and
for names differing only in capitals when the destination cannot keep them; it *notes*
capitals kept in a case-sensitive folder, a path of 260 or more characters (handled
automatically), symbolic links (need Administrator or Developer Mode), and too little free
space (every system). `smartpack l` ends with a note about capital clashes and very long
names. No archive field was added: all of it follows from the names. Tested: made-up
entries in `selftest.py` (every build), a normal pack/list/extract on Windows. Not tested:
a real archive with `x` and `X` extracted on Windows (none can be made here; needs one
packed on Linux), and the window's display of the notes.

**Next task for the Windows session (asked 2026-12-12): why does `fsutil` say "not supported"?**
The check script skips the case-sensitive test because `fsutil file setCaseSensitiveInfo`
answered "The request is not supported" (even in an Administrator shell). Find out why,
changing nothing permanent without telling the owner. In an Administrator PowerShell:

1. `fsutil fsinfo volumeinfo C:` (and the drive holding `%TEMP%`): is it NTFS?
2. `mkdir C:\casetest` then `fsutil file setCaseSensitiveInfo C:\casetest enable`, then
   `fsutil file queryCaseSensitiveInfo C:\casetest`. Note the exact output of each.
3. `Get-WindowsOptionalFeature -Online -FeatureName Microsoft-Windows-Subsystem-Linux`
   (the Linux side's unconfirmed guess: Windows 10 needs this feature before per-folder
   case sensitivity works). **Do not install it or restart without asking the owner.**
   If it is off, say so and what installing it would involve.
4. Remove `C:\casetest` (`fsutil file setCaseSensitiveInfo C:\casetest disable` first if it
   was enabled). If `setCaseSensitiveInfo` worked, run `python src\windowscheck.py`
   again in the Administrator shell and report the case-sensitive result, including
   whether new folders inherit the setting.
5. Then try `python src\windowscheck.py --scan` on a small folder on the `Z:` share that
   holds `x` and `X` (create one on the Linux side if none exists; ask the owner).

Write the findings under "Windows results" below, commit and push.

**Windows results (2026-12-12, Windows 10, WinLibs GCC 16.2, CMake, Python 3.15.2, no `xz`):**

- `compile.cmd` built `tensorpack.exe` and passed the self-test with no fixes needed.
- `python src\windowscheck.py` in an Administrator shell: long paths PASS (448
  characters packed, tested, extracted); symbolic links PASS; case-sensitive folders
  SKIP (`fsutil` said "The request is not supported", so items 2 and 3 above are still
  unanswered; cause not investigated). `--scan` on a share not tried.
- Real models from `MusicGen\cache`, packed with `smartpack c`, Python `lzma`:
  `vae-BF16.gguf` + `Qwen3-Embedding-0.6B-Q8_0.gguf` + a text file: 1,121,581,890 to
  867,440,640 bytes (77.34%), pack 6.7 s, `t` 5.2 s; `x` then SHA-256 compare of every
  file matched.
- The three large Q8 files (2.5, 4.5 and 5.3 GB) plus `cache\git` (44 files, 50 MB):
  12,364,930,221 to 10,640,732,160 bytes (86.06%), 71 entries; pack 224.5 s, `t` 52.1 s,
  all verified. Models 12,312.7 MB went through `tensorpack`, 23 git files to general,
  4 files (52 MB) stored. Not extracted and compared (only `t`).
- PowerShell shows the progress line on stderr as a `NativeCommandError`; the exit
  status is 0.

**Not part of this task but open on Windows:** no `xz` program means Python's `lzma`
(same format and size, blocks of 192 MB on all cores); `tensorpack.exe` is not CPU
tuned (measured on Linux: no gain from tuning there). `TO-DO.md` lists two planned
features (PAR2 recovery, link-based deduplication).

## Decisions made

| Topic | Decision |
|---|---|
| Format | `.smpk`. I found it did not appear to be taken |
| Models vs other files | Custom compressor for model files; generic tools (`xz`) for the rest |
| Modules | By file format and by number type, not by model family. Adding one means adding a file |
| Old archives | I confirmed on 2026-11-29 that none need to stay readable |
| Language | Python for the command is fine with me. C++ only for the model compressor. A C++ rewrite for a single native binary is not needed |
| Distribution | Compile on the user's own machine, tuned to its CPU. No shared prebuilt binary |
| Layout | Sources in `src/`, one compile and install script in the root |
| Install | Script offers a system-wide install; if declined, the build stays in `build/` |
| Dependencies | Use the system compiler. Since 2026-12-05 `compile.sh` offers to install whatever is missing (was: name it only). Installed packages are not tracked or removed |
| Archive layout | Frozen as of 2026-12-05. Ordinary files stay in solid `.tar.xz` groups, so getting one means decompressing its group up to it; accepted |
| Windows | Same code and same archives as Linux, not a fork. Order changed 2026-12-06: the Windows command line first, then the GUI on both systems |
| GUI | A 7-Zip-like file manager window, in Python with PySide6 (Qt), on Linux and Windows, after the Windows command line works |
| Windows build | CMake, no CPU tuning (must run on any x86-64 PC), one self-contained `tensorpack.exe` (MinGW builds link statically). Python stays a separate install for now |
| Dropped | Downloading Zig into a temp folder (not wanting to depend on a less mainstream tool); tracking and removing installed packages |

## Layout

    compile.sh                build, self-test, install, uninstall
    README.md                 usage, and how to add a module
    handoff.md                this file
    src/smartpack             the command (Python), a thin layer over smpk.py
    src/smpk.py               archive logic, shared by the command and the GUI
    src/smartpack-gui         the window (PySide6)
    src/platform.hpp          every Linux/Windows difference: mapping, temp folders, UTF-8 names, Windows name rules
    src/selftest.py           build self-test (compile.sh and compile.ps1)
    CMakeLists.txt, compile.ps1   Windows build (CMake also works on Linux)
    compile.cmd               double-click launcher for compile.ps1 (a .ps1 opens in an editor); pauses when given no arguments
    .gitattributes            Windows scripts CRLF, compile.sh LF
    src/tensorpack.cpp        engine: archive, duplicates, threads, identify
    src/module.hpp            format and codec interfaces, self-registration
    src/pool.hpp              worker threads
    src/common.hpp, coder.hpp, sha256.hpp
    src/formats/              gguf.cpp, safetensors.cpp
    src/codecs/               bytes.cpp, q8.cpp, kquant.cpp, float.cpp
    build/                    compiled output, safe to delete
    fulltest/                 archive and log of the full run, not source

`../MusicGen/modelpack/` is the earlier working folder (original `ggufpack`, plus
`analyze.py`, which tries compressors on samples). **SmartPack is the copy to
change.** There is no git repository here.

## Whole-folder run (2026-12-10)

`GenerativeWorkbench`, run on Linux: 96,253,288,566 to 72,406,149,120 bytes
(75.22%) in 1 h 53 min, 239,653 entries. Not yet tested with `t`. My earlier
comparison (about 96.9 GB of input, so not exactly the same data): `xz -9e` 79.45%
in 18.9 h, `testa.7z` 81.19%.

A run from Windows over the share failed and cannot be trusted for this folder:
it has names differing only in capitals (terminfo `x` and `X`). Offered, not yet
decided: have the Windows build detect that and stop.

## Smaller archives (2026-12-10): format 3, `TPAK0002`

I lifted the frozen layout and said old archives need not be readable ("shrink the
snot out of these files"). Built, not committed:

- **Hint codecs** (`src/codecs/f16ref.cpp`, IDs 10 and 11, F16 only). `tensorpack`
  samples every pair of files sharing tensor names, builds a tree from the best
  root (`relate`), and stores files in that order so a hint is always in an earlier
  file. A chunk records its hint (`rfile`, `roff`). On whole files with
  RealVisXL as the hint this saved 1.25 GB (animaPencil), 0.70 (animagine) and
  0.47 (Illustrious).
- **Repeated data** (`src/repeats.hpp`, `tensorpack repeats`): content-defined
  chunks across ordinary files; runs of 64 KB or more are left out and recorded as
  `holes` in the manifest, always pointing at a first appearance. Chunk-level
  measurement on the whole folder: 2.8 GB repeats (twin git packs, libtorch
  copies), estimated 1.3 GB off the archive. Not yet measured end to end.

**Whole folder with format 3 (2026-12-11), `fulltest3/`:** 96,230,205,626 to
68,836,771,840 bytes (71.53%; format 2 gave 75.22% on nearly the same content).
`t` passed all 239,780 entries. Pack 1 h 47 min, test 1 h 1 min. Repeated data
left out: 2.60 GB. Saved by group: models 2.44 GB, stored 0.95, programs 0.11,
general 0.07. The 30 model files alone: 70.10 to 54.99 GB (78.44%).

**PyTorch module (2026-12-11), `src/formats/pytorch.cpp`:** reads the zip that
`torch.save` writes (stored entries only, zip64 handled) and a small bounds-checked
interpreter for `data.pkl` that builds plain values only and runs nothing. F32,
F16 and BF16 storages go to the float codecs; the rest is the byte model. No names,
so no hints. Real files: 120 `.pt`/`.pth`/`.ckpt` files, 6.29 GB, to 5.01 GB with
`tensorpack` (all 120 decoded and matched), against 5.39 GB for `xz -9` file by
file. Not recognised: the older non-zip format (for example GFPGANv1.4.pth, and
about 0.6 GB in all); these stay with `xz`. `selftest.py` builds a hand-made
checkpoint, so every build covers the reader.

**Measured, not built:**
- Git packs inflated before `xz`: 42 MB samples from the start of each pack gave,
  as a share of the pack bytes, comfyui 47% (as is 98%), a1111 68% (97%),
  stable-diffusion.cpp 98% (no gain). Perhaps 1.5 GB in all. 93 to 100% of
  objects re-deflate bit for bit with this machine's zlib; another zlib (Windows
  Python) may not, so restoring would depend on the zlib used.
- Not tried: the older PyTorch format; a float codec using the row's typical size;
  hint codecs for BF16.

## Progress and log (2026-12-09)

Added after my long run of the whole shared folder gave no sign of life, then
failed with no record. The error from that run is not recorded.

- `smpk.Reporter` is the progress callback for the command and the window: status
  line (redrawn by its own thread) and `ARCHIVE.smpk.log`.
- `progress(done, total, what, current)`; `current` is (number, count, name, bytes
  done, size). Text in `what` after a comma is a detail, not a new step.
- `tensorpack`'s progress lines now end `file N at BYTES`; rebuild so the binary
  matches (an old one shows no model progress).
- Tested on Linux: terminal and redirected output, unreadable file, SIGTERM, a
  failing `xz`, extract; archive contents identical to the previous version.
- Not tested: the window (no PySide6 for this user), Windows.
- Unchanged: one unreadable, vanished or changed file still stops the whole run
  and discards the partial archive.

## compile.sh

- `./compile.sh` builds, tests, then asks `Install system-wide? [y/N]`. Without a
  terminal it only builds. Also `--install`, `--no-install`, `--uninstall`,
  `--prefix DIR` (default `/usr/local`), `--deps`, `--no-deps`.
- Missing requirements are listed with the exact commands, then `Install them now?
  [Y/n]`. System packages go through apt, dnf, pacman, zypper or apk with `sudo`.
  PySide6 comes from the system if it has a package (checked first), else from
  PyPI (`PySide6-Essentials`, about 85 MB) into a private environment at
  `${XDG_DATA_HOME:-~/.local/share}/smartpack/venv`, plus `libxcb-cursor0`, which
  Qt from PyPI needs to open windows on X11. The GUI must use that environment's
  Python when the system's has no PySide6. Ubuntu 24.04 (and so Mint 22) has no
  PySide6 package and refuses `pip install --user`, hence the private environment.
- A missing compiler, Python or `xz` stops the build; a missing PySide6 does not.
- `--uninstall` leaves the private environment and says where it is.
- Uses `$CXX`, else `g++`, else `clang++`, with CPU tuning (`-march=native`).
- Builds `tensorpack.cpp` with every `.cpp` in `formats/` and `codecs/`.
- Installs to `PREFIX/lib/smartpack/` with a link at `PREFIX/bin/smartpack`, using
  `sudo` only if needed. Will not replace a `smartpack` it did not create.

## How it works

**Container (`.smpk`, version 3):** a plain tar holding `manifest.json.xz` (type,
mode, time, size, SHA-256 and group of every entry), `general.tar.xz`,
`programs.tar.xz` (x86 filter), `audio-N.tar.xz` (delta filter for PCM WAV),
`stored.tar` (incompressible) and `models.tpak`. Only the groups needed are
present. Identical files are stored once.

**Choosing:** `tensorpack probe` is asked about every unique file. Those with a
recognised format and at least one tensor that has a codec go to `models`; the
rest, including damaged model files, go to the generic groups.

**Extraction safety:** names are validated, data goes to a staging folder and is
checked by SHA-256, links are created after file data, existing files are never
overwritten, setuid and setgid are dropped from files.

**tensorpack (`TPAK0002`):**

- Identical tensors within or across files are stored once (only tensors that have
  a codec).
- Q8_0: block scales and int8 weights are coded separately with a binary range
  coder, using each column's and block's typical magnitude.
- BF16, F16, F32: sign and exponent are modelled, and the leading mantissa bits.
  F16 and F32 also model the lower bits, which helps rounded or converted values.
- Q4_K and Q5_K: each weight is predicted from the value that stands for zero
  (worked out from the stored scale and minimum) and the scale's size. Q6_K: from
  the column's typical magnitude and the sub-block's relative scale.
- Other tensor types and headers use a plain byte model. Chunks that do not shrink
  are stored raw. Chunks are 16 MB and coded in parallel.
- Reads an archive embedded in another file (`-s OFFSET SIZE`).
- `x ARCHIVE DEST NAME...` extracts only the files named. Duplicates may borrow
  ranges from files not asked for; walking duplicates last to first finds every
  range needed, and only chunks overlapping those are decoded, into sparse scratch
  files that are deleted afterwards. Only the files asked for are checksummed.

**Speed (2026-12-01):** none of this changes the archive bytes. Measured on a 4.5 GB
set: pack 278 s to 115 s, test 257 s to 121 s.

- Duplicate search compares the first and last 4 KB of equal-length tensors and
  reads in full only those that match, instead of hashing everything first.
- A background thread (`FileHasher`) checksums each file while it is being written
  or decoded. Unpacking therefore needs chunks and duplicates in file order, not
  overlapping, each duplicate copying from earlier data; other layouts are refused.
- `Pool` (`src/pool.hpp`) replaces one thread per chunk, with `3 x threads` chunks
  in flight, so one slow chunk no longer leaves cores idle.
- Faster SHA-256 (about 200 MB/s, was 100). Branch-free range coder; divisions
  replaced by lookup tables in the Q8, Q6_K and float codecs (about 19% faster).
- Six cores give only about 3.4 times one core on this CPU (shared execution units).
- The profiler (`perf`) is blocked on this machine, so changes were measured, not profiled.
- Not done: Python still hashes every file before `tensorpack` reads it again;
  letting `tensorpack` supply the hashes for model files would save one full read.

**Compatibility:** codec IDs are permanent (list in `README.md`). A changed codec
gets a new ID; changes to the range coder or archive layout need a new magic.

## GUI plan (agreed 2026-12-05)

1. Done: decisions recorded; `smartpack` split into `smpk.py` (logic) and the command.
2. Done: single-file extraction in `tensorpack` (format unchanged).
3. Done: `compile.sh` offers to install what is missing (see "compile.sh" above).
4. GUI: read-only browser (manifest only, instant), then extracting all or selected
   files with progress and the same safety rules, then creating archives.
5. Windows command line (2026-12-06, before the GUI): see "Windows" below.
6. Done 2026-12-06: the GUI (see "GUI" below). Next: packaging as a download
   (bundled Python, an installer, a Linux menu entry), none of it started.

## GUI (2026-12-06)

- `src/smartpack-gui`: one folder at a time (folders first), Open, New archive,
  Extract (selection, else everything), Test, Up, drag and drop, progress with
  Cancel. All archive work is in `smpk.py`, on a worker thread.
- If the system Python lacks PySide6 it restarts itself in the private environment.
- `smpk.extract(select=, base=, progress=)` writes only the chosen items, directly
  into the destination; needed data also covers duplicate sources and hard-link
  targets, which are decoded in staging and discarded. `progress` may raise
  `smpk.Cancelled`. `tensorpack` prints progress when `SMARTPACK_PROGRESS` is set.
  Very long model selections decode all models (Windows command-line limit).
- Tested on Linux, off-screen: 20 window checks; every one of 21 entries of a mixed
  archive extracted alone and compared (data, mode, time, links); cancel at several
  points of extract and compress leaves nothing; command line unchanged. This found
  that a hard link extracted without its target lost its mode and time (fixed).
- Not tested: on a real screen (drag and drop, file dialogs, appearance), the window
  on Windows, `compile.ps1`'s new PySide6 step and `smartpack-gui.cmd`, and
  archives with very many entries.
- Not done: opening a file by double-click, drag out of the window, adding to or
  deleting from an existing archive (the format is written once).

## Large folders on Windows (2026-12-06, after my first real GUI run)

I saw "starting..." for a long time with one of 24 cores busy and little network
traffic: the scan, which reported nothing and ignored Cancel.

- `scan` reports `scanning: N found, in FOLDER`, can be cancelled, and uses
  `os.scandir`. On Windows hard links are looked for only among files with identical
  content (`LAZY_LINKS`), so no per-file query. A folder that contains itself (a
  file server showing a symlink as a real folder) stops with a message.
- Without `xz`, `ParallelXz` compresses 192 MB blocks on all cores as separate xz
  streams (readable by any build and by `xz`).
- Tested on Linux: lazy hard-link manifest identical to the normal one; scan cancel;
  loop detection with a simulated server; 117 MB of text 66 s on one thread, 25 s on
  six, same size, 7 streams; cancel immediate; self-test, selection and window tests.
- Not tested on Windows: how much faster the scan is, and whether the share's file
  IDs make loop detection work. Why my run was slow is not confirmed.
- Still one thread: the first checksum pass, and the trial compression that picks a
  method for each file.

## Windows (2026-12-06)

**Changes for it** (Linux output unchanged, checked byte for byte):

- `platform.hpp` holds `Map` (POSIX `mmap` or Win32 file mapping), temp folders,
  terminal detection, binary stdin/stdout, UTF-8 command line (`CommandLineToArgvW`),
  `createNew`, `syncFile`, and the Windows file-name rules. File names are UTF-8
  strings inside the program; `P()`, `U()`, `G()` convert to and from paths.
- `tensorpack -I c ARCHIVE` reads (path, stored name) pairs, NUL-terminated, from
  stdin. Python uses it instead of a tree of symlinks, which Windows only allows
  with privileges. Same archive bytes.
- Extraction removes the folders it created if it fails (this also fixed an empty
  leftover folder on Linux), and removes scratch files before them.
- Python: `tensorpack.exe` on Windows; Python's `lzma` when there is no `xz` program
  (`SMARTPACK_PYTHON_LZMA=1` forces it, for tests); Windows name rules at extraction
  (`SMARTPACK_WINDOWS_NAMES=1` applies them on any system, as does building
  `tensorpack` with `-DSMARTPACK_WINDOWS_NAMES`); symlink failures on Windows are
  warnings (exit status 2); permissions stored as 0644/0444/0755 when packing on
  Windows; read-only files handled when cleaning up.
- Not done: paths over 260 characters (needs the long-path setting), symlink
  targets written with backslashes, NTFS alternate streams and attributes.

**Tested 2026-12-06** (MinGW-w64 13 cross-compiler through CMake, run under Wine 9):

- `tensorpack.exe` (3 MB, no DLLs) writes archives byte-identical to the Linux
  build's, and each reads the other's. All 15 subsets of four models extract
  correctly; Unicode folder and file names (packed on either system); the native
  Windows name rules; damaged data fails its checksum and leaves nothing behind;
  `-j`, `t` and `l`.
- Linux after all of this: archive identical to the original build's, 31 subsets,
  under address, undefined-behaviour and thread checkers; `smartpack` output
  identical to the previous version and with `SMARTPACK_PYTHON_LZMA=1`.

**On real Windows (reported by me, 2026-12-06):** after two fixes `compile.cmd`
built and passed its self-test (WinLibs GCC 16.2 from `winget`, Python 3.15), which
covers `compile.ps1` and `smartpack c/t/l/x` there. The fixes: PowerShell hid the
self-test's error text; `os.fsync` on a read-only handle fails on Windows. The list
below was written before that.

**Not tested:**

- **The Python layer on Windows** (`os.name == "nt"`): permissions, hard links,
  symlink warnings, `smartpack.cmd`, `selftest.py`. The Linux switches above cover
  the logic only. I tried Python.org's embeddable Python 3.12.8 under Wine; the
  system declined to run it because its checksum could not be checked against the
  published one (the download is in the scratch folder). Needs a real Windows machine,
  or a checked download.
- **`compile.ps1`**: written without PowerShell to run it. Expect fixes. `compile.cmd`
  was tested under Wine's `cmd` against a stand-in `powershell.exe`: arguments, path,
  exit status and the pause rule work; not on real Windows.
- **The MSVC build** (only MinGW's `g++` was used), and real Windows rather than Wine.
- `winget` package IDs (`Python.Python.3.12`, `Kitware.CMake`,
  `BrechtSanders.WinLibs.POSIX.UCRT`) were written from memory.

## Measured on this machine (AMD FX-6300)

**Full run (passed, twice):** all 43 model files in MusicGen, VideoGen and ImageGen
(`cache/models`, `custom`, `ondemand`). The second run, on 2026-12-01, used the
faster build described under "Speed"; its model archive is byte-identical to the
first run's (both 99,849,112,949 bytes).

| | |
|---|---|
| Size | 119,680,395,518 to 100,142,551,040 bytes (83.67%), saved 19.5 GB |
| Duplicate tensors | 1.65 GB of the saving |
| Files | 40 through `tensorpack`, 3 PyTorch files through `xz` |
| Pack | first run 8411 s (2 h 20 min); faster build **4561 s (76 min)** |
| Test | first run 6067 s (1 h 41 min); faster build **2895 s (48 min)**; all checksums matched |
| Peak memory, largest process | about 29 GB resident on a 31 GB machine, both stages (files are memory-mapped) |

Archives, logs and the exact builds used are in `fulltest/` (first run) and
`fulltest2/` (second), about 100 GB each; safe to delete once no longer wanted.

**K-quant codecs, two whole models, `tensorpack` without and with them:**

| File | Archive, % of original | Pack | Test |
|---|---|---|---|
| Qwen3-4B Q4_K_M (2.50 GB) | 97.6 to 93.4 | 116 to 135 s | 134 to 118 s |
| umt5-xxl Q5_K_M (4.15 GB) | 99.6 to 94.6 | 166 to 200 s | 187 to 169 s |

One run each. On 1 MB samples from seven models the codecs gave Q4_K 93.2%, Q5_K
94.4% and Q6_K 94.7%, against 98.4%, 101.0% and 100.2% for the byte model.
Contexts were chosen on those samples. Ruled out for Q4_K and Q5_K: column
history, exact scale values and the stored minimum as contexts did no better.

**Five safetensors files with `smartpack`** (RealVisXL, Qwen 3 0.6B, two image
VAEs, one Wan LoRA; current version): 9,132,494,718 to 6,198,169,811 bytes
(67.87%). Pack 581 s, test 484 s. All checksums matched. No duplicate tensors in
this set.

**Samples of 25 to 34 MB, F16 codec before and after modelling the low bits:**
RealVisXL 83.3% to 67.2%, another SDXL checkpoint 83.4% to 78.3%; other F16
samples changed by 0.2 points or less. RealVisXL had its lowest 3 bits zero in
93% of sampled values.

**Samples through the first version** (lower is better):

| Data | Its coder | `xz -6` |
|---|---|---|
| F16, most files | 79-84% | 84-90% |
| BF16 | 64-67% | 67-72% |
| F32 | 83% | 92% |
| Q8_0 | 93-94% | 96-97% |
| Q4_K, IQ4_XS | 97-98% | 98-99% |
| Q5_K, Q6_K | 99-100% | 100% |

**Five ACE-Step models, first version:** 13,434,246,272 to 11,456,160,857 bytes
(85.28%), 0.87 GB of it duplicate tensors. Pack 741 s, decode and verify 768 s.

**Survey of 43 model files** in MusicGen, VideoGen and ImageGen: GGUF (Q8_0, BF16,
F16, F32, Q4_K, Q5_K, Q6_K, IQ4_XS), safetensors (F16, BF16, F32, a few integer
tensors) and three PyTorch zip files. About 1.75 GB of 119.6 GB of tensor data was
duplicated.

Q8 and K-quant weights are close to random. Do not expect large lossless gains.

## Tested (2026-11-29)

- Module split alone: archive byte-identical to the first version's on 4.9 GB
  (real Q8, BF16, F16 and K-quant GGUF, a duplicate, a safetensors file, a
  truncated and an empty GGUF).
- All 40 GGUF and safetensors models are recognised and their tensors accepted.
- With address and undefined-behaviour checkers: unusual safetensors headers, 600
  damaged inputs, 400 damaged archives. No crashes; whatever packed also verified.
  This found and led to fixing an implausible row length that produced an archive
  that could not be unpacked.
- Mixed-folder round trip with contents, types, modes, link counts, times and link
  targets matching; existing files not overwritten; truncated and version 1
  archives refused.
- A new format module added as one file was built and used with no other edits.
- Speed-ups: archives byte-identical to the previous build's (4.5 GB set, a set
  with duplicates in many positions, and the full run); each build reads the
  other's archives; damaged-input suite under address, undefined-behaviour and
  thread checkers; seven forged layouts refused.
- `compile.sh`: build, self-test, install to a temporary prefix, use, uninstall.

**2026-12-05 (`smpk.py` split, single-file extraction):**

- Model archive byte-identical to the previous build's; old and new `smartpack`
  give identical listings and manifests on a mixed folder, and each extracts the
  other's archive exactly. Install and uninstall to a temporary prefix.
- All 31 subsets of a five-file set with duplicates across files, within a file,
  over several chunks and an empty file: each output matches, nothing left over.
  Also under address, undefined-behaviour and thread checkers.
- With the chunks of two files damaged, files that do not borrow from them still
  extract; the damaged ones fail their checksum.
- 400 damaged and re-signed indexes with subsets, under the memory checkers: no
  crashes. This found that a file which could not be allocated (disk full, or a
  damaged size) was left behind as `.partial` by `tensorpack` alone; now removed.
- ThreadSanitizer needs `setarch -R` on this kernel (address randomisation).

**2026-12-05 (`compile.sh` installing requirements), on Mint 22.3 with apt:**

- Without a terminal: lists them, installs nothing, builds.
- `--deps` with `sudo` replaced by a recorder: the right apt commands, and PySide6
  6.12.1 really installed into a scratch private environment; it starts
  (offscreen). A second run finds it and does not download again.
- A missing compiler stops the build with the command that would fix it.
- Not tested: a real `sudo` install, and dnf, pacman, zypper and apk (package names
  are checked as available before use; PySide6 falls back to PyPI if not).

- K-quant codecs: random, constant and sparse blocks with odd row lengths under
  the memory checkers; both whole models above matched their checksums.

## Not tested

- Extracting the full archive to a destination and comparing with the originals
  (`t` checks every file against checksums taken from them).
- A real install into `/usr/local` and the `sudo` path.
- `clang++`, other Linux distros, other CPU types.
- Little RAM, only partly: on 2026-12-05 `tensorpack` packed and tested a 1.45 GB
  BF16 model (LTX 2.5 video VAE, to 66.17%) with memory capped at 512 MB and no
  swap: pack 28 s, test 45 s. The "29 GB resident" of the full run is mostly
  mapped model pages, which the system drops and rereads when short. Not measured:
  how much slower it is than uncapped, many files at once, and `xz` for ordinary
  files (about 670 MB per thread at `-9`, held to half of RAM).
- Whether an archive made on one CPU type decodes on another (the coder uses integer
  arithmetic and assumes little-endian, so it is expected to).

## Limits

- Needs free space beside the archive of about twice its size while packing; `t`
  needs room for the whole uncompressed content.
- Owner, group, ACLs and extended attributes are not stored.
- Damage is detected, not repaired.
- Ordinary files can be recovered with `tar` and `xz`; models need SmartPack, so
  keep the source with the archives.
- PyTorch files (`.bin`, `.pth`) have no format module.

## Possible next steps

Proposed, not yet approved:

- PyTorch zip format module (little data on this machine: about 0.35 GB).
- IQ4_XS codec (about 0.4 GB here).

Others:

- Speed: measure where time goes before optimising.
- A version number and automated tests in the repository.
