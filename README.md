<p align="center"><img src="docs/logo.svg" width="96" height="96" alt="AetherNode logo"></p>

# AetherNode

A network lighting node that takes sACN/Art-Net in and drives lights over whatever protocol they
speak: BR Mesh / FastCon Bluetooth bulbs and Aputure Sidus Mesh lights. Full spec: `SPEC.md`.

**Status:** 0.15.0 InDev. A standalone wireless node with a control page (Live with a console-style programmer, looks, cue lists,
schedule, Show mode, a list of the other nodes and one-click updates for all of them), sACN/Art-Net/OSC
input, Bluetooth output to BR Mesh bulbs and Aputure (Sidus Mesh) lights, and clusters of nodes that
share their lights and show. Next: one node running the show for the whole cluster, and the Aputure
lights' built-in effects. Setup and use: `docs/standalone-setup.md`. Release notes: `CHANGELOG.md` (written in
`changelog.json`).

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
