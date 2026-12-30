# SmartPack – Development TODO

## 1. PAR2 Recovery (done 2026-12-27, see README "Recovery data")

- [ ] Try it on Linux.
- [ ] Recovery data from the window.
- [ ] Skip the separate check before `a` if it proves slow on large archives.

---

## 2. Optional Hard-Link and Junction Deduplication During Extraction

### Goal

Reduce extracted storage requirements by identifying identical files and directory structures and optionally using filesystem links instead of creating independent copies.

This feature must be opt-in. Normal extraction behavior must remain unchanged.

### Research and Design
- [ ] Investigate how SmartPack currently identifies duplicate files.
- [ ] Determine whether existing archive metadata can identify byte-identical files without additional hashing.
- [ ] Compare actual file contents when identifying duplicates. Do not rely solely on filenames, file sizes, timestamps, or metadata.
- [ ] Use cryptographic hashes to identify potential matches, with byte-for-byte comparison where necessary to confirm identity.
- [ ] Establish whether file hashes can be reused during extraction.
- [ ] Determine when hard links are appropriate for individual files.
- [ ] Investigate junctions for identical directory structures where supported.
- [ ] Distinguish hard links, symbolic links, and directory junctions.
- [ ] Establish cross-platform compatibility and filesystem limitations.
- [ ] Ensure hard links are only created between files on the same filesystem/volume.
- [ ] Determine how directory junctions should interact with existing directory structures.

### Extraction Integration
- [ ] Add an optional deduplication parameter to extraction.
- [ ] Identify files with identical contents.
- [ ] Extract the first occurrence normally.
- [ ] Create hard links for subsequent identical files.
- [ ] Evaluate junction creation for eligible duplicate directory structures.
- [ ] Preserve the original directory structure and filenames.
- [ ] Ensure link creation failures are handled safely.
- [ ] Fall back to independent extraction when linking is unavailable or unsuitable.
- [ ] Ensure existing extraction behavior remains unchanged when the feature is disabled.

Potential CLI syntax:

```bash
smartpack extract archive.smpk --hardlink
```

Alternative naming:

```bash
smartpack extract archive.smpk --hardlink-duplicates
```

### GUI Integration
- [ ] Add an opt-in checkbox during decompression.
- [ ] Label the option clearly: "Use links for identical files and directories."
- [ ] Display a warning explaining that changes to linked files affect all linked copies.
- [ ] Explain filesystem and platform limitations.
- [ ] Report storage savings after extraction.

Suggested warning:

"Identical files may share the same underlying storage. Modifying the contents of one hard-linked file will also modify every other hard-linked copy. Deleting one filename does not delete the underlying data while other links remain."

### Testing
- [ ] Test archives containing multiple byte-identical files.
- [ ] Test files with identical sizes but different contents.
- [ ] Test files with identical contents but different metadata.
- [ ] Test nested directory structures.
- [ ] Test junction creation for eligible duplicate directories.
- [ ] Test hard-link creation across different directories.
- [ ] Test behavior when links are unsupported.
- [ ] Test behavior when extraction crosses filesystem boundaries.
- [ ] Confirm modifications propagate between hard-linked files.
- [ ] Confirm deleting one linked filename leaves other links intact.
- [ ] Verify storage savings.
- [ ] Confirm normal extraction remains unaffected.

### Documentation
- [ ] Document hard-link and junction behavior and limitations.
- [ ] Explain the differences between hard links, symbolic links, and junctions.
- [ ] Explain shared-data modification warnings.
- [ ] Document CLI and GUI options.
- [ ] Document platform-specific limitations.

---

## 3. Integration with GenerativeWorkbench (see `proposal.md`)

Phases 1 and 2 are SmartPack's part. Done: `--json` on `c`, `x`, `t` and `l`, and the
exit-status table (README). Still to do:
- [x] `x --only NAME`: extract chosen entries from the command line, checked, exit 6 for an
      unknown name (2026-12-27).
- [ ] `t --only`: verify chosen entries without writing them.
- [ ] `--on-conflict skip|replace|rename` for extraction (today it always refuses).
- [ ] `identify --json`, and a progress stream on standard error that a program can read
      (one JSON object per line, behind a switch).
- [x] Adding assets later: `smartpack a` (merged 2026-12-27).
- [ ] Check what restoring one model costs when it needs a related model's data (README
      says it decodes what it borrows from; the time and scratch space are not measured).
- [ ] A short integration guide for other programs: the commands, JSON, exit codes, and
      the rule that an original is deleted only after `t` or entry verification passes.
- [ ] Later: whole-file restore through a virtual file system (ProjFS on Windows, FUSE on
      Linux), and random access to parts of a model (needs an archive layout for it).

---

## 4. Other ideas

- [ ] Read model files in order while compressing. Measured 2026-12-14: 21 GB of models
      packed in 736 s from two hard drives (CPU about 5%, about 27 MB/s) and in 113 s from
      NVMe (CPU about 90%). Expected cause: many threads reading different places in
      memory-mapped files. Not yet changed or re-measured.
- [ ] Stop reading every file twice (Python's checksum pass, then `tensorpack`), and stop
      copying `models.tpak` into the archive afterwards (about 30 s of 113 s on NVMe).
- [ ] Not worth doing: GPU compression (the coder is sequential, and the drive or the
      CPU is the limit, not arithmetic).
- [ ] Older PyTorch format; `.tflite` and ONNX files (small); IQ4_XS codec.

---

### Adding to an archive

- Check an addition without decoding its base a second time.
- Allow a second level of hints where it saves enough: smaller, slower to restore.
- Each `a` writes the whole index and manifest again (small beside the models).
- Nothing removes a file or reclaims space; that takes a new archive.
- `.smpk-check-*` and `.tensorpack-add-*` folders stay after a force-kill, as with `c`.
- The window cannot add yet. `add()` is in `src/smartpack` until then.

---

## 5. General Design Principles

- Optional features should not compromise existing workflows.
- No archive format changes are planned (2026-12-27), short of a major bug.
- External recovery and parity workflows must remain independent.
- Avoid introducing mandatory dependencies for optional functionality.
- Preserve data rather than silently modifying or overwriting it.
- Provide meaningful error messages and safe fallbacks.
- Prioritize cross-platform compatibility where practical.

## Desired End Result

SmartPack gains **Link-Based Deduplication** as an optional capability: extracted
files that are identical can share filesystem storage.
