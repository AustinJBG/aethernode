<p align="center"><img src="docs/logo.svg" width="96" height="96" alt="AetherNode logo"></p>

# AetherNode

A network lighting node that takes sACN/Art-Net in and drives lights over whatever protocol they
speak: BR Mesh / FastCon Bluetooth bulbs and Aputure Sidus Mesh lights. Full spec: `SPEC.md`.

**Status:** 0.17.0 InDev. A standalone wireless node with a control page (Live with a console-style programmer, looks, cue lists,
schedule, Show mode, a list of the other nodes and one-click updates for all of them, pulled from an update feed), sACN/Art-Net/OSC
input, Bluetooth output to BR Mesh bulbs and Aputure (Sidus Mesh) lights, and clusters of nodes that
share their lights and show. Next: one node running the show for the whole cluster, and the Aputure
lights' built-in effects. Setup and use: `docs/standalone-setup.md`. Release notes: `CHANGELOG.md` (written in
`changelog.json`).

## Flashing

No PlatformIO needed to put AetherNode on a board:

- **Web installer:** open https://austinjbg.github.io/aethernode/ in Chrome or Edge on a computer,
  pick the board (ESP32 DevKit or WT32-ETH01), click **Install** and pick the USB port. Then join
  the node's own Wi-Fi (**aethernode-xxxx**, password **aethernode**) to set it up.
- **Script:** download `aethernode-<version>-<board>.bin` and `flash.ps1` or `flash.py` from the
  [releases](https://github.com/AustinJBG/aethernode/releases), then
  `.\flash.ps1 aethernode-<version>-esp32dev.bin COM5` (or `python flash.py <file> <port>`).
  Needs Python and `pip install "esptool>=4.7,<5"`.
- **Update a running node over Wi-Fi** (keeps its settings): upload
  `aethernode-<version>-<board>-ota.bin` on its **Setup > Firmware** page, or
  `curl -F firmware=@aethernode-<version>-esp32dev-ota.bin http://<node-ip>/api/update`
  (add `-u admin:<password>` once it has an admin password).

A USB install erases the node's settings (Wi-Fi, passwords, lights, mesh key): download a backup
first. Release images carry no mesh key, so before pairing BR Mesh bulbs, restore a backup or type
`newkey` on the USB console (Aputure lights don't need one). Details: `docs/standalone-setup.md`.

### Releases

Pushing a tag `v<version>` (matching `version.h`) runs `.github/workflows/release.yml`: it builds
both boards, makes the merged images (`scripts/release_images.py`, offsets from the PlatformIO
build), attaches them to a GitHub release and publishes the installer (`installer/index.html`) and
images to GitHub Pages. One-time setup in the repo settings:

1. **Settings > Pages > Build and deployment > Source: GitHub Actions.**
2. **Settings > Environments > github-pages > Deployment branches and tags:** add the tag rule
   `v*` (out of the box only the default branch may deploy to Pages).

Pages on a private repository needs a paid GitHub plan, and the site is public either way.

## Quick start (firmware)

1. Install [PlatformIO](https://platformio.org/install/cli).
2. Copy `config/lights.example.json` to `config/lights.local.json` and fill in the mesh key and light IDs.
   That file is git-ignored; the build turns it into a git-ignored header.
3. From `firmware/`: `pio run -e esp32dev -t upload`, then `pio device monitor`. Type `help`.

Tests without hardware: `pio test -e native` (runs in CI).

Layout: `firmware/lib/aether_core` is the hardware-free logic (FastCon encoder, BR Mesh driver and
scheduler, channel map, console, throughput tests); `firmware/src` is the ESP32 glue.

## Updates (publishing a release)

Nodes update themselves from a feed (Setup > System > Updates): `latest.json` lists the newest
version, its notes and, for each board, a bin's URL, size and sha256. The node downloads the bin
over HTTPS (public CA roots), checks both, and restarts into it on trial, rolling back by itself if
it doesn't come up healthy. Its feed URL is the `otaFeed` setting, shared by a cluster; the default
is `https://github.com/AustinJBG/aethernode-releases/releases/latest/download/latest.json`.

Pushing a `v*` tag that matches `version.h` (e.g. `git tag v0.17.0 && git push origin v0.17.0`) runs
`.github/workflows/ota-release.yml`: it builds both boards, writes the feed with
`scripts/ota_feed.py` and publishes it. This repo is private, so the feed goes somewhere public
(no token ever goes on a node). Set one or both, in Settings > Secrets and variables > Actions:

- **A public releases-only repo** (matches the nodes' default feed). Create an empty public repo
  `AustinJBG/aethernode-releases`. Make a fine-grained personal access token with access to that
  repo only and *Contents: Read and write*; save it here as the secret `OTA_RELEASES_TOKEN`, and
  add the variable `OTA_RELEASES_REPO` = `AustinJBG/aethernode-releases`. Each tag becomes a
  release there holding `latest.json` and the bins.
- **A folder on the Unraid runner**, served by a web server with a real certificate (nodes accept
  only https with a publicly trusted certificate, so a self-signed one won't do): mount a share
  into the runner container and add the variable `OTA_PUBLISH_DIR` = that path inside the
  container. Then set each node's feed to `https://<your host>/<path>/latest.json`.

With neither set, the feed is only kept as the run's `ota-feed` artifact. To try it without a
board: `python scripts/ota_feed.py --out ota esp32dev wt32-eth01` after building both envs.

## Licence

MIT, see `LICENSE`. Third-party code and credits: `THIRD_PARTY.md`.
