<p align="center"><img src="docs/logo.svg" width="96" height="96" alt="AetherNode logo"></p>

# AetherNode

A network lighting node that takes sACN/Art-Net in and drives lights over whatever protocol they
speak: BR Mesh / FastCon Bluetooth bulbs and Aputure Sidus Mesh lights.

**Status:** 0.38.0 Alpha. A standalone wireless node with a control page (a console-style
programmer, scenes, cuelists, schedule, Show mode, a list of the other nodes and one-click updates
for all of them, fetched by the page from an update feed), sACN/Art-Net/OSC input, Bluetooth output to BR Mesh
bulbs and Aputure (Sidus Mesh) lights with their built-in effects, and clusters of nodes that share
their lights and show, with one node (the leader) running the show for all of them. InDev means
not yet released for production use. Setup and use: `docs/standalone-setup.md`. Scripting a node:
`docs/api.md`. Release notes: `CHANGELOG.md` (written in `changelog.json`). `SPEC.md` is the
original build plan: it marks what was built and what was not.

## Flashing

No PlatformIO needed to put AetherNode on a board:

- **Web installer:** open https://austinjbg.github.io/aethernode/ in Chrome or Edge on a computer,
  pick the board (ESP32 DevKit or WT32-ETH01), click **Install** and pick the USB port. Then join
  the node's own Wi-Fi (**aethernode-xxxx**, password **aethernode**) to set it up: the setup page
  opens by itself, or browse to http://192.168.4.1.
- **Script:** download `aethernode-<version>-<board>.bin` and `flash.ps1` or `flash.py` from the
  [releases](https://github.com/AustinJBG/aethernode/releases), then
  `.\flash.ps1 aethernode-<version>-esp32dev.bin COM5` (or `python flash.py <file> <port>`).
  Needs Python and `pip install "esptool>=4.7,<5"`.
- **Update a running node** (keeps its settings): **Setup > System > Updates > Check for
  updates**, then **Install**: the node downloads the new firmware itself (in a cluster, **Install
  on every member** on the leader does them all). Or upload
  `aethernode-<version>-<board>-ota.bin` on its **Setup > System > Firmware** page, or
  `curl -u admin:<admin-password> -F firmware=@aethernode-<version>-esp32dev-ota.bin http://<node-ip>/api/update`
  (with the admin password once one is set).

To update every node of a cluster from a Windows PC in one go, members first and the leader last:
`scripts\flash-cluster.ps1 <node-ip> <node-ip> ...` (it asks for the admin password, checks each
node comes back on the new version before it goes on, and stops at the first that doesn't).
`node scripts/cluster-leaders.mjs <node-ip> ...` shows who each node says leads.

A USB install erases the node's settings (Wi-Fi, passwords, lights, mesh key): download a backup
first. Release images carry no mesh key, so before pairing BR Mesh bulbs, restore a backup or type
`newkey` on the USB console (Aputure lights don't need one). Details: `docs/standalone-setup.md`.

**The page over the USB cable**, for when a node's Wi-Fi can't be reached: plug the node into a
laptop and run `python scripts/usb-page.py` (needs pyserial, which comes with esptool), then open
the address it prints, http://127.0.0.1:8080 (a second node plugged in gets 127.0.0.2:8080). It is
the node's own page and logins, carried over the cable; the node doesn't restart when the script
opens its port. Firmware 0.38.0 or later. Add `--share` to reach it from a phone or tablet too,
at the laptop's own address (port 8080, 8081 for a second node): on the laptop's Mobile hotspot,
or the same Wi-Fi where the network lets its devices reach each other.

### Releases

Pushing a tag `v<version>` (matching `version.h`) runs `.github/workflows/release.yml`: it builds
both boards, makes the merged images (`scripts/release_images.py`, offsets from the PlatformIO
build), attaches them to a GitHub release and publishes the installer (`installer/index.html`) and
images to GitHub Pages, along with the update feed nodes check (`scripts/ota_feed.py`). Running it
by hand on a branch builds everything without publishing anything.

A tag publishes only when its commit is on `main` and `firmware.yml` passed on it (merge the
branch first, then tag), and when its version is newer than the one the live feed offers (to
publish the same or an older version on purpose: Actions > Release > Run workflow on the tag, with
**republish** ticked). The feed's and the release's notes cover every release since the version
the live feed offered. After publishing, the run downloads the live feed and each update file and
checks them. `release_images.py` and `ota_feed.py` refuse a build that carries this PC's mesh key
(one made with `config/lights.local.json`); `--local` makes files named `-local` that must stay on
this PC.

One-time setup in the repo settings:

1. **Settings > Pages > Build and deployment > Source: GitHub Actions.**
2. **Settings > Environments > github-pages > Deployment branches and tags:** add the tag rule
   `v*` (out of the box only the default branch may deploy to Pages).

3. **Settings > Actions > General > Fork pull request workflows:** require approval for all
   external contributors. (CI runs on GitHub's own runners, never on a self-hosted one.)
4. Recommended: **Settings > Environments > github-pages > Required reviewers:** add yourself, so
   a release reaches the feed only once you approve the deploy in the run.

**The update feed.** `https://austinjbg.github.io/aethernode/ota/latest.json` lists the newest
version, its notes and, for each board, its update file's URL, size and sha256. The node's page
reads it: the browser downloads the file, checks the size and sha256, and uploads it to the node,
which restarts into it on trial, going back by itself if it doesn't come up healthy. The node
itself never goes to the internet. The feed address is the `otaFeed` setting (Setup > System >
Updates), shared by a cluster; point it somewhere else to use your own host (https, and it must
send `Access-Control-Allow-Origin: *`, as GitHub Pages does). Nothing on a node needs a token.

## Quick start (firmware)

1. Install [PlatformIO](https://platformio.org/install/cli).
2. Copy `config/lights.example.json` to `config/lights.local.json` and fill in the mesh key and light IDs.
   That file is git-ignored; the build turns it into a git-ignored header.
3. From `firmware/`: `pio run -e esp32dev -t upload`, then `pio device monitor`. Type `help`.

Tests without hardware, all run in CI: `pio test -e native` (the logic), `pio test -e native-asan`
(the same tests with AddressSanitizer and UBSan, which stop at a memory error the plain run
misses), and `node firmware/web/test/page-test.mjs` (the control page: its scripts parse, and run
against a stand-in node).

Layout: `firmware/lib/aether_core` is the hardware-free logic (FastCon encoder, BR Mesh driver and
scheduler, channel map, console, throughput tests); `firmware/src` is the ESP32 glue.

## Licence

MIT, see `LICENSE`. Third-party code and credits: `THIRD_PARTY.md`.
