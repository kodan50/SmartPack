# SmartPack

Lossless archiver (`.smpk`) with a custom compressor for model files (GGUF and
safetensors).

## Build

    ./compile.sh

Compiles for this computer's CPU into `build/`, runs a self-test, then asks
whether to install system-wide (default: no). Options: `--install`,
`--no-install`, `--uninstall`, `--prefix DIR`, `--deps`, `--no-deps`.

Needs a C++17 compiler (`g++` or `clang++`), Python 3.8+ and `xz`; the GUI also
needs PySide6. The script lists anything missing and offers to install it with
the system's package manager (apt, dnf, pacman, zypper or apk), using `sudo`.
Where the system has no PySide6 package (Ubuntu 24.04 and Mint 22, for example),
PySide6 comes from PyPI into `~/.local/share/smartpack/venv` for this user only.
`--deps` installs without asking; `--no-deps`, or running without a terminal,
only lists them. A missing PySide6 does not stop the build. Python and `xz` are
also needed to run SmartPack. Re-run the script after changing the source or
moving to a different CPU.

## Windows (command line)

    compile.cmd              (double-click it, or run it in a terminal)
    .\compile.ps1            (the same, from PowerShell)

`compile.cmd` exists because double-clicking a `.ps1` file opens it in an editor; it
runs `compile.ps1` with the execution policy bypassed, passes on any arguments, and
waits for a key at the end if you gave none, so the window stays open.

Builds `tensorpack.exe` with CMake and a C++17 compiler (Visual Studio Build Tools
or MinGW), tests it, and puts `smartpack.cmd` and the program in `build\`. Missing
Python, CMake or compiler are offered through `winget`; `-Deps` installs without
asking, `-NoDeps` only lists them. Use `build\smartpack.cmd` where this file says
`smartpack`. The Windows build is not tuned to one CPU, so it runs on any x86-64
PC. Archives are the same on both systems: each reads the other's.

* `xz` is not needed on Windows: without it Python's own `lzma` compresses 192 MB
  blocks in parallel (one thread per core, using at most half the memory at about
  900 MB a thread). Data under one block still uses one core.
* Names Windows cannot create (`a:b`, `CON`, a trailing dot, two names that differ
  only in capitals) stop extraction with a message naming the file; listing works.
* Symbolic links need Administrator rights or Developer Mode. Without them a link is
  left out with a warning and the command exits with status 2. It is never replaced
  by a copy of its target, since a copy no longer follows the original.
* Permissions, owner and extended attributes do not exist on Windows; archives made
  there store 0644 (0444 if read-only) for files and 0755 for folders.
* Very long paths: paths of 240 characters or more are given to Windows in its
  extended-length form (`\\?\`), which needs no setting. Not yet confirmed on a
  real Windows machine: run `python src\windowscheck.py`.
* Names that differ only in capitals (`x` and `X`) cannot exist side by side in an
  ordinary Windows folder. Extraction checks whether the destination folder tells
  them apart (an Administrator can make one so with
  `fsutil file setCaseSensitiveInfo "FOLDER" enable`) and refuses otherwise.
  Packing from a folder that shows such names, such as a Linux share, stops with
  a message: run SmartPack on the machine that holds the files.

## Use

If not installed, use `build/smartpack` in place of `smartpack`.

    smartpack c backup.smpk /path/to/folder more/files   # compress
    smartpack l backup.smpk                              # list
    smartpack t backup.smpk                              # full test, keeps nothing
    smartpack x backup.smpk /restore/here                # extract and verify
    smartpack x backup.smpk /restore/here --only models/a.safetensors   # just that one
    smartpack identify /path/to/files                    # format and number types

`--only NAME` takes a name as `l` shows it, a file or a folder, and may be repeated for
names in the same archive folder. It lands directly in the destination, without the folders
above it, and is checked like any extraction. A name that is not in the archive exits 6.

## Adding to an archive

    smartpack a backup.smpk new-model.safetensors more/files     (or: smartpack add ...)

A file that is already in, under the same name and with the same contents, is
skipped. A different file of the same name stops it (exit 5) and changes nothing.
`--json` gives `added` (names) and `archive_bytes`. New models are decoded and
compared before they are committed, so there must be temporary space for them
beside the archive. A killed run leaves the old archive readable. Nothing removes
a file or reclaims space; that takes a new archive. The window cannot add yet.

Before packing, `smartpack plan PATH...` names the related models under the
paths, the best one to start each family with and estimated sizes. It writes
nothing.

## Recovery data

    smartpack c --recovery 5 backup.smpk /path/to/folder   # archive plus 5% recovery data
    smartpack protect backup.smpk [--recovery N]           # make or remake it for an existing archive
    smartpack repair backup.smpk                           # repair a damaged archive

Recovery data is PAR2 files beside the archive (`backup.smpk.par2` and
`backup.smpk.vol*.par2`). Keep them with it and keep its name. It needs the `par2`
program: `compile.ps1` offers to download par2cmdline-turbo into `build\` and
`compile.sh` offers the system's `par2` package.

* At 5%, up to about 5% of the archive's blocks can be rebuilt. An archive is cut
  into about 2000 blocks, and a damaged spot costs at least one whole block.
* `a` checks the archive first, then makes new recovery data at the same
  percentage. Both read the whole archive. A damaged archive is not added to.
* `t` checks the recovery data's view of the archive before its own test.
* `repair` keeps the damaged file as `backup.smpk.1`, so it needs free space for a
  second copy. Delete it once `t` passes.
* If an add is interrupted the recovery data is out of date: run `smartpack t`,
  then `smartpack protect`.
* It repairs damage, not a lost drive: keep a second copy elsewhere.
* The window does not make, check or use recovery data.

## For other programs: `--json` and exit status

`c`, `x`, `t` and `l` take `--json`: one JSON object on standard output, with
progress and messages kept on standard error. `l --json` gives the archive's
entries (name, type, mode, `mtime_ns`, and for files `size`, `sha256`, `method`,
`same_as`), read from the manifest alone. The others give `{"ok", "exit", "command",
"archive", ...}` plus counts, or `"error"` and `"log"` when they fail.

| Exit | Meaning |
|---|---|
| 0 | Done |
| 1 | Other error |
| 2 | Done, with warnings (for example a symbolic link left out) |
| 3 | Not a usable archive: missing, not `.smpk`, truncated, or unsafe names |
| 4 | Data damaged: a checksum or the compressed data failed |
| 5 | Conflict: something already exists at the destination, or the destination cannot hold the names |
| 6 | A requested name is not in the archive |
| 7 | Interrupted |
| 64 | Wrong command line |

## Progress and log

`c`, `t` and `x` keep one status line up to date: percent of the whole job, the
step, the file in hand and how far into it, speed and time left (while packing or
extracting) and elapsed time. When the output is not a terminal, a line is printed
every minute instead.

They also append to `ARCHIVE.smpk.log`, beside the archive: the command, each step,
each file packed or extracted, a status line every minute, and why it stopped if it
did. The window writes the same log. After a failure, the `stopped at:` line names
the step and file. A killed or crashed run leaves the log ending at the last line
written.

* `xz` reads ahead of what it has compressed, so the file shown can be a little
  ahead. After the last file it is still working: the step then says `finishing`
  and how much has been written, which grows a block at a time.
* The time left is a guess from the speed so far and can be far out.

## The window

    smartpack-gui [backup.smpk]          Linux (build/smartpack-gui if not installed)
    build\smartpack-gui.cmd              Windows

A file-manager view of an archive. Opening reads only the file list, so it is quick
for any size. Double-click folders; **Extract** takes the selected items, or the
whole archive if nothing is selected; **Test** checks every file; **New archive**
(or dropping files on the window) creates one. Everything can be cancelled and
leaves nothing behind, and as on the command line nothing is ever overwritten.
Extracting a file from a group of ordinary files means decompressing that group up
to it, so it can take a while even for a small file; models are decoded on their own.

## What it does

* Model files go to `tensorpack`, which stores identical tensors once and
  models the layout of each number type. Files are recognised by their contents,
  not their names. Other files go to `xz`, with extra filters for x86 programs
  and WAV audio. Incompressible files are stored; identical files stored once.
* Related models: where files hold F16 weights with the same names and sizes (such
  as fine-tunes of one base), one is stored in full and the others are coded using
  it as a hint. It is chosen by sampling; names of files do not matter.
* Repeated data: stretches of 64 KB or more that already appeared in another
  ordinary file (or earlier in the same one) are stored once.
* Extracting a hinted model, or a file with repeated data, also decodes what it
  borrows from, so it can take longer and needs the temporary space.
* Keeps permissions, modification times, symlinks, hard links and empty folders.
  Not owner, group, setuid, ACLs or extended attributes.
* Never overwrites. If extraction fails its checks, nothing is left in the
  destination.

| | Handled |
|---|---|
| Formats | GGUF, safetensors, PyTorch checkpoints (zip format: `.pt`, `.pth`, `.ckpt`) |
| Number types | Q8_0, Q4_K, Q5_K, Q6_K, BF16, F16, F32 (PyTorch: BF16, F16, F32) |

Other number types in these formats (such as IQ4_XS) get a generic byte model and
shrink very little. PyTorch files in the older, non-zip format are not recognised and
go through `xz`; pickled objects inside a checkpoint are never run.

## Good to know

* Packing needs free space beside the archive of about twice the archive's size.
  `t` needs room for the whole uncompressed content.
* An `.smpk` is a tar, but files with repeated data are incomplete in their group,
  and models need `tensorpack`: keep this source with your archives.
* No changes to the archive format (3) are planned, short of a major bug that needs one. Formats 1 and 2 cannot be read, and builds from
  before adding was introduced refuse archives that were added to.
* Damage is detected; repairing it needs recovery data (see above).

## Adding a format or number type

`smartpack identify` shows what is not covered: a file that is "not recognised"
needs a format module; a type listed with codec "none" needs a codec.

* **Format** (`src/formats/NAME.cpp`): `detect` recognises the file from its
  contents; `parse` lists each tensor's type name, position, length and row
  length. See `gguf.cpp` and `safetensors.cpp`. If the type names match existing
  codecs, nothing else is needed.
* **Codec** (`src/codecs/NAME.cpp`): an `encode` and `decode` pair for one type
  name. See `q8.cpp`.

Each module registers itself (see `src/module.hpp`), and `compile.sh` builds
every `.cpp` in those two folders.

A codec's ID is stored in archives. Never reuse an ID, and never change what an
existing one decodes: give the changed codec a new ID, and keep the old one if
archives that use it matter. IDs used: 0 stored, 1 bytes, 2 q8, 3 bf16, 4
retired, 5 f32, 6 f16, 7 q4k, 8 q5k, 9 q6k, 10 f16-diff and 11 f16-context
(both use a hint, see `RefCodec`). Next free: 12.

Files from a new format are only checked for safety by what you write: use the
bounds-checked `Reader` and treat every value in a file as untrusted.

## Layout

    compile.sh          build and install
    src/smartpack       the command (Python)
    src/smartpack-gui   the window (Python, PySide6)
    src/smpk.py         archive logic the command uses (and the GUI will)
    src/selftest.py     the build's self-test, used by compile.sh and compile.ps1
    src/repeats.hpp     finding data that repeats between ordinary files
    src/platform.hpp    everything that differs between Linux and Windows
    CMakeLists.txt      build description (compile.ps1 uses it; Linux can too)
    compile.ps1         build and test on Windows
    compile.cmd         double-click launcher for compile.ps1
    .gitattributes      keeps Windows scripts CRLF and compile.sh LF
    src/tensorpack.cpp  model compressor: archive, duplicates, threads
    src/*.hpp           shared code and the module interfaces
    src/formats/        one file per file format (gguf, safetensors, pytorch)
    src/codecs/         one file per number type
    build/              output (safe to delete)
