# AetherNode

A network lighting node that takes sACN/Art-Net in and drives lights over whatever protocol they
speak. The first output driver works with BR Mesh / FastCon Bluetooth lights. Full spec: `SPEC.md`.

**Status:** 0.1.0 InDev. Phase 1 (protocol proof): serial commands, own-key pairing and throughput
tests on an ESP32 DevKit. Release notes: `CHANGELOG.md` (written in `changelog.json`).

## Quick start (firmware)

1. Install [PlatformIO](https://platformio.org/install/cli).
2. Copy `config/lights.example.json` to `config/lights.local.json` and fill in the mesh key and light IDs.
   That file is git-ignored; the build turns it into a git-ignored header.
3. From `firmware/`: `pio run -e esp32dev -t upload`, then `pio device monitor`. Type `help`.

Tests without hardware: `pio test -e native` (runs in CI).

Layout: `firmware/lib/aether_core` is the hardware-free logic (FastCon encoder, BR Mesh driver and
scheduler, channel map, console, throughput tests); `firmware/src` is the ESP32 glue.

## Licence

MIT, see `LICENSE`. Third-party code and credits: `THIRD_PARTY.md`.
