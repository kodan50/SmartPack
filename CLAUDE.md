# SmartPack

Lossless archiver (`.smpk`) with a custom compressor for model files. Read
`README.md` for use and `handoff.md` for state, decisions and measurements.

- The repository is `kodan50/SmartPack` and is public: keep personal details out of it.
- Standalone project: include only what we built. Never commit models, archives
  (`.smpk`, `.tpak`), `build/` or `fulltest/`.
- Codec IDs in `src/codecs/` are stored in archives: never reuse one or change what
  it decodes (see `README.md`).
- Keep `handoff.md` current when decisions, measurements or layout change.
