# Control panel notes

Requirements for the node web app and controller app that came up outside SPEC.md.

## Changelog page (AG, 2026-11-27)

The control panel has a changelog page in the same format as Ocelot's:

- Release notes live in `changelog.json` at the repo root: a list of releases, newest first, each with
  `version`, `stage` (`InDev`, later `Alpha`, ...), `date` and `entries`.
- Each entry has a `type` (`added`, `changed`, `fixed`, `removed`), a short `title` and a one- or
  two-sentence `detail`, written for the people running the show, not for developers.
- Each release shows as "0.1.0 InDev · 2026-11-27", with entries grouped Added, Changed, Fixed,
  Removed, each keeping its order.
- `CHANGELOG.md` is generated from it (`node scripts/changelog-md.mjs`). CI fails if it's out of
  date, or if the newest release doesn't match the firmware version in `version.h`.
- The node's web app ships a gzipped copy of `changelog.json` in flash, so the page works with no
  internet. The controller app reads the same file.
