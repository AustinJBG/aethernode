# AetherNode — Build Spec

Nov 27, 2026 · AG

## Status: what was built

*Checked against firmware 0.19.27 InDev, 1 December 2026.*

This is the plan the project started from, kept for its reasoning. It was written before most of
the firmware existed, and the build went another way in places. **Don't plan a rig from this
file.** How a node behaves is in `docs/standalone-setup.md`; how to script one is in `docs/api.md`.
Where they disagree with this file, they are right. Below this section the text is as first
written, apart from a few lines marked *(not built)* or *(built differently)*.

**Not built**

- **The controller app** (the whole "Controller app spec" section, and phases 6 to 8). `app/` is
  empty. The show logic runs on the node instead: looks, up to 8 cue lists, a schedule and effects.
  Whatever this plan gives the app (finding nodes, patching across nodes, relaying sACN) is absent
  unless listed as built on the node.
- **USB as a way to control lights**: the ENTTEC framing, "USB mode", "USB is always on", a laptop
  on USB running a cluster. The USB port is a text console at 115200 baud and the port used to
  flash the board.
- **Relay between nodes.** Cluster frames go one hop, so every member has to hear the leader
  directly.
- **One owner per light, enforced.** Nothing stops two standalone nodes, or two clusters, from
  driving the same bulb. A node only checks its own list for duplicates and overlapping addresses.
- **A sequence counter owned by the leader, and every member sending every command.** One node
  sends to each light: the leader, unless the light's "Sent by" names another node.
- **A list of allowed OSC senders.** OSC has no password and no sender check.
- **Settings for** HTP on the dimmer, the source timeout (fixed at 2.5 s), the crossfade between
  sources (fixed at 1 s), the Art-Net priority (fixed at 100), what to do when the signal is lost
  (the lights hold), a dimmer curve and minimum level per fixture, and the fixed colour of the
  1-channel personality (always white). Some of the logic is in the core with no setting that
  reaches it.
- A gamma curve, emitter declarations and a strobe channel, Onyx fixture profiles, the relay
  driver for power-cycling a branch, and the fallback address when DHCP fails.
- Temperature in the status, and rates per second (totals are shown).
- From "Development practices": `docs/hardware-test.md`, clang-format, Prettier and ESLint, Vitest
  and Playwright, a runnable simulator, an API version number, and migration of older settings
  (older settings load because missing fields keep their defaults).

**Built differently**

- **Two drivers**, not one: BR Mesh bulbs and Aputure (Sidus Mesh) lights, with 7 and 9-channel
  personalities for Aputure.
- **BOOT button:** a press turns pairing mode on or off, a 3-second hold starts the access point,
  a 10-second hold resets the network settings and passwords (not a factory reset: that is on the
  page). Holding it at power-up starts the ESP32's loader. The WT32-ETH01 has no button and no LED.
- **Node names** are `aethernode-` and the last four hex digits of the board's address.
- **Cluster:** the leader alone merges the inputs and runs the show, and the members pass sACN,
  Art-Net, page, HTTP and OSC control to it. The link runs on the channel the Wi-Fi is on and
  follows it; there is no channel to set. When a member dies the leader takes over sending to its
  lights. A cluster has a name, a key and a priority per node; the universe is each node's own.
- **sACN multicast** is joined only on Ethernet with the option on. Unicast always works.
- **The page** has the tabs Live, Looks, Cues, Lights and Setup (Nodes, Network, Output, Security,
  System). Live is a programmer (select lights, then set them with shared faders), not a fader per
  fixture. The live connection is a WebSocket on port 81, for up to 3 pages; more pages poll.
- **Pairing:** the node listens for new bulbs only while pairing mode is on (5 minutes). A mesh
  key is made with `newkey` on the USB console or comes from a backup; the page has no control
  for it.
- **Status and settings (with the secrets left out) can always be read without a login.** It is
  not an option.
- **Refresh:** a value is sent again 0.12 s, 1 s and 3 s after its last send, each time with a new
  sequence number (0.33.2; before, the same packet, and no third). After that, when nothing
  else is being sent, each settled light gets its value again in turn: a bulb every 12 s, an
  Aputure light every 15 s, never an Aputure effect (0.24.0; before, nothing was refreshed on a
  timer).
- **Watchdog:** a software check of the main loop, 20 seconds, not a hardware watchdog. A node
  that is on the Wi-Fi or the cable but can't send for a minute also restarts. A node on its own
  carries on with its show after a crash, a watchdog or a software restart (0.25.0; before, the
  power-up look replaced it).
- **Update rollback:** new firmware runs on trial, and three starts without one healthy minute
  (up a minute and on the network or its access point; five minutes without counts as a failed
  start) go back to the old one. An interrupted upload leaves the running firmware in place.
- **Identify** flashes for 5 seconds unless told longer.
- **Tunables:** only the send time is a stored setting. The gap and the per-light interval are set
  from the USB console and last until a restart.
- **Access-point fallback:** the time is in the settings (`apFallbackS`) but the page has no field
  for it, and a node that had been on the Wi-Fi waits 3 minutes.
- **Power-up look:** kept with the show, and used only if one is chosen.
- **Process:** release notes are written in `changelog.json` and `CHANGELOG.md` is generated. CI
  runs on pushes to main and on pull requests. The page is tested by a Node script against a
  stand-in node, not in a browser. The operator guide is `docs/standalone-setup.md`, which is long.

**Built, and not in this plan:** the Aputure driver and its lights' built-in effects, effects run
by the node, several cue lists, the schedule, Show mode, adopting new nodes over the cluster link,
the cluster's shared access point, the update feed with one-click updates, and encrypted backups.

**Built but not yet proven on hardware:** the WT32-ETH01 (Ethernet) board's behaviours. The code
is there and compiles in CI.

## Overview

**AetherNode — sACN/Art-Net lighting node for wireless and wired fixtures.** Ethernet in, through the air out.

We're building **AetherNode**: a network lighting node that takes sACN in and translates it into whatever protocol a light speaks, with one output driver per protocol. The first driver makes Grace's BR Mesh Bluetooth lights behave like DMX fixtures. A controller app on the production PC handles the show logic, and because the node speaks sACN, Onyx and Companion can drive the same lights.

**Goals**

- Live control with no lag: faders and the colour picker update while you drag, unlike the BR Mesh app.
- Programmable fade times, groups, scenes and cue lists.
- Standard sACN input, so the node behaves like any other node on the production network.
- Production reliability: hold last look on signal loss, a known state at power-up, no dependency on Home Assistant or the cloud, and nodes that keep talking to each other and the lights even when the network goes down.
- Portable and repeatable: set up once, plug in at every event, and run standalone (own access point or USB) when there's no network.
- No reliance on the BR Mesh app: AetherNode pairs lights to its own mesh key.

**Out of scope for v1:** any driver other than BR Mesh (the driver interface is built now so more can be added later), pixel effects, Home Assistant integration.

## System architecture

```
Companion ──HTTP/OSC──────────────────────┐
    │                                     │
    └─HTTP/OSC─> Controller app (PC) ──sACN or USB──┐
                                          ▼         ▼
Onyx ──────────sACN / Art-Net────────> AetherNode (ESP32) ──Bluetooth (FastCon)──> BR Mesh lights
                                          ▲                                          (Manger, Gate, Far group…)
Phone or laptop ──WebSocket (node's built-in web app)──┘
```

Companion can talk to the node directly or through the controller app. The app reaches the node over sACN or a USB cable, Onyx sends sACN or Art-Net, and any phone can open the node's own web app. The node merges them by priority and sends the result to the lights over Bluetooth.

## Hardware

Build and test on the WROOM-32 boards already on hand. For the permanent install, move to a wired-Ethernet ESP32.

| Role | Board | Why |
| --- | --- | --- |
| Development and test | AITRIP ESP32-WROOM-32 DevKit (USB-C, CP2102) — 4 on hand | Bluetooth and Wi-Fi on board, the most widely supported ESP32 |
| Production node | WT32-ETH01 (ESP32 + LAN8720 Ethernet) | Wired sACN in, Bluetooth out; frees the radio from Wi-Fi, which shares airtime with Bluetooth on the ESP32 |

- **Power:** USB 5 V on the DevKit; the WT32-ETH01 takes 5 V or 3.3 V from a small supply inside the box.
- **Enclosure:** Plastic IP65 box (metal blocks Bluetooth), cable gland for power and Ethernet, mounted high and out of direct sun.
- **Placement:** Central to the lights. Add a second node if one can't reach the far group (about 100 ft away).
- **Front-panel basics:** *(built differently)* the board's BOOT button turns pairing mode on or off with a press, starts the access point when held 3 s, and resets the network settings and passwords when held 10 s. The on-board LED shows network and data state.
- **Labelling:** each node is labelled with its name (`aethernode-1`…). Every node's access point starts with the password `aethernode` (0.30.1), so set an admin password at each site.
- **Spare:** keep one flashed, configured spare per event. A backup config restores it in a minute.
- **Power quality:** use a known-good 5 V supply. Brownout detection is on, so a sagging supply restarts the node into its power-up look instead of leaving it in a strange state.

## Firmware spec (ESP32 node)

The node's core job is translation: merge the inputs, work out which lights changed, and send those changes through each light's driver as fast as it can take them. It also runs a small standalone playback (stored scenes and fades), so it can handle a small event with no console or app.

**Stack:** PlatformIO + Arduino framework, C++. Custom firmware, not ESPHome.

**Protocol references** (FastCon / BR Mesh, reverse-engineered):

- [KDragon75/fastcon](https://github.com/KDragon75/fastcon) — Arduino/ESP32 library for pairing and controlling FastCon lights. Reference only: it has no licence, so don't copy its code. Notes: byte order is blue, red, green; brightness runs 0–127.
- [dennispg/esphome-fastcon](https://github.com/dennispg/esphome-fastcon) — ESPHome component confirmed working with BR Mesh floodlights; includes how to find the mesh key. MIT licensed.
- [ArcadeMachinist/brMeshMQTT](https://github.com/ArcadeMachinist/brMeshMQTT) — MQTT gateway proof of concept. Reference only: no licence.
- [Mooody's protocol write-up](https://mooody.me/posts/2023-04/reverse-the-fastcon-ble-protocol/) — packet structure and encryption.

**Inputs and arbitration**

Every input becomes a source with a priority, and the node merges them per fixture, the way a console merges sACN.

| Input | Default priority | Notes |
| --- | --- | --- |
| Park (web app or API) | Overrides everything | Pins a fixture at a value until cleared; flagged clearly in the UI |
| USB serial | 150 | ENTTEC DMX USB Pro–style framing (see Network and connection modes) |
| sACN (E1.31) | From the packet (0–200, usually 100) | UDP 5568, unicast or multicast; honours per-address priority (start code 0xDD) if sent |
| Art-Net 4 | 100 | UDP 6454; answers ArtPoll so Onyx and other consoles can discover the node |
| Node playback (scenes, API, web faders) | 50 | Below the network on purpose, so a console takes over as soon as it starts sending |

- Highest priority wins per fixture. At equal priority the latest source wins (LTP), with an option for HTP on the dimmer channel.
- A source drops out after 2.5 s of silence. Control passes to the next source down through a short crossfade (configurable), never a snap.
- Every default priority above is configurable, and the web app and API show which source is controlling each fixture.
- Grand master and blackout apply after the merge, so they cover every source.

In a cluster, input that reaches any member travels the cluster link with its original priority, so every member computes the same merge and sends the same look.

**Output: FastCon over Bluetooth**

- Converts each fixture's channels to a FastCon command (on/off, brightness 0–127, colour; white mode if the bulbs support it).
- Sends a command only when that light's output value changed since its last send.
- Scheduler: a queue of changed lights, served round-robin with a per-light minimum interval, so one busy light can't starve the rest. The newest value wins, and stale queued values are discarded.
- Tunables in config: advertisement burst length, gap between commands, per-light minimum interval.

**Config and status**

- Settings stored on the board (NVS; a file on the flash filesystem since 0.21.0): network (Wi-Fi or Ethernet, static IP), universe, start address, mesh key, fixture list (light ID → DMX address), loss behaviour, power-up look.
- Built-in web app for control, patch, settings and status (see Node control below).
- OTA firmware updates over the network; USB only for the first flash.

**Output drivers**

The firmware routes each patched fixture to an output driver. v1 ships one driver, BR Mesh, but the interface exists from day one, so a new protocol is a new driver, not a rewrite.

- Driver interface: `begin()`, `setFixture(id, values)`, `tick()` (sends queued changes), `status()`. Each driver owns its own scheduler and rate limits.
- Radio budget: wireless drivers share the ESP32's single 2.4 GHz radio with Wi-Fi. On the Ethernet board the radio is free for Bluetooth, and wired drivers use no airtime.
- Candidate future drivers: wired DMX out (RS485 transceiver), PWM or relay outputs, other reverse-engineered BLE lights (connection-based, so only a few per node).

## Network and connection modes

The node runs on the production network when there is one, and on a single cable when there isn't.

| Mode | Hardware | Use it for | How it works |
| --- | --- | --- | --- |
| Ethernet | WT32-ETH01 | Permanent installs and bigger events | Wired to the production switch, or one cable straight to the laptop |
| Wi-Fi client | Any board | Development; events with an outdoor AP | Joins the production SSID on 2.4 GHz; shares the radio with Bluetooth |
| Own access point | Any board | Small events with no network | The node creates its own WPA2 network; the laptop or phone joins it |
| USB serial | Any board | No network at all | Laptop to node over USB; the controller app relays sACN from Onyx and Companion commands down the cable |

- **Mode order:** Ethernet if the link is up, then Wi-Fi client, then its own access point as a fallback after a configurable timeout. USB is always on alongside any of them.
- **Forced AP:** a setting (or holding the BOOT button at power-up) starts the access point straight away, for events where you know there's no network.

**Addressing and discovery**

- DHCP with a reservation by default, static IP optional (address, mask, gateway and DNS on Setup > Network). Not built yet: falling back to a configured address when Ethernet gets no DHCP answer; today a fixed address is used always or not at all.
- mDNS name per node (`aethernode-1.local`), so you never have to hunt for an IP.
- Answers Art-Net ArtPoll with its name, IP and universe, so Onyx and other consoles list it.
- Prints mode and IP over USB at boot. The on-board LED shows the state: no network, network up, receiving data.

**USB serial protocol**

- DMX frames use ENTTEC DMX USB Pro framing (start byte 0x7E, label 6 "send DMX", length, data, end byte 0xE7). It's public, documented and easy to test.
- Extra message types for commands (scene recall, park, blackout) and for status sent back to the PC.
- Bandwidth: a full universe is about 520 bytes per frame, roughly 21 KB/s at 40 frames/s, well inside a 921,600-baud link.
- Don't count on Onyx detecting the node as a USB-DMX device. Plan on Onyx → sACN on the laptop → controller app → USB.

**Network practice**

- Keep it on the production VLAN/SSID with no internet needed. Use unicast sACN by default; if you use multicast on wired links, turn on IGMP snooping on the UniFi switches. Never use multicast to Wi-Fi nodes.
- Wi-Fi nodes: 2.4 GHz, a fixed channel, mounted near the AP. The web app shows signal strength and warns when it's weak.
- **Multiple nodes:** each one gets a unique name. Nodes either work as a cluster (shared patch, all sending the same state) or standalone (their own patch and universe). Two nodes that aren't in the same cluster must never drive the same light. See Clusters and redundancy.

**Security**

- Admin password on the web app and API, with an optional read-only status view without login. An API token for Companion.
- With an admin password set, the show runs for anyone who reaches the node, and settings, OTA updates, backup, restore, factory reset, cluster changes and the token need the password (the API token isn't enough). The page asks for it in its own login box, once per browser. A "Lock the page" switch makes running the show need the login (or the API token) too. A node with no password takes everything, its first password included, from any network, and says so. A cluster has one admin password and one token. The mesh key is write-only in the UI and never shown again after saving. AetherNode generates the site's own mesh key and includes it, encrypted, in config backups, because losing it means re-pairing every light.
- The own-AP network uses WPA2 with a configurable password.
- sACN and Art-Net have no authentication, which is why they stay on the production VLAN.

## Clusters and redundancy

Nodes can form a **cluster** and behave as one device: one patch, one look, and any node reaching any light. The **cluster link** keeps them talking to each other and to the lights even when the production network goes down. Both are part of v1.

**Node roles** (set per node in the web app, changeable at any time)

| Role | What it does | Use it for |
| --- | --- | --- |
| Standalone | Its own patch, universe and scenes; ignores other nodes | A one-off job: a special fixture group, a different universe, a separate area |
| Cluster member | Shares the cluster's patch and look, and sends every change to the lights it can reach | Covering a big area; lights can move anywhere with no re-pairing |
| Cluster leader | A member that also runs the cluster's playback (scenes, cues, fades) and owns the FastCon sequence counter | Elected automatically; set a preferred leader if you want one |

- A site can run several clusters and standalone nodes at once, each on its own universes. Each cluster has a name, a cluster key and a universe list.
- A node belongs to one cluster at a time. Moving it is a setting, not a reflash.
- Every light belongs to one cluster or one standalone node, never both. The patch enforces it.

**The cluster link (ESP-NOW)**

- Nodes talk directly over ESP-NOW: peer to peer, with no access point or router, encrypted with the cluster key.
- **No replays:** each frame carries the sender's counter, which only goes up (it is stored, so a restart doesn't reuse one). A node that has just started knows nobody's counter yet, so it takes another node's frames only once that node echoes the random session number it started with: a recording made before can't (0.22.2).
- **One format at a time:** a node on firmware with another cluster frame format is listed as needing the same firmware, and the node with the newer format neither leads nor sends to lights while it hears one on an older format, so a cluster being updated never has two leaders (0.23.0).
- What it carries: the merged look (only the fixtures that changed), cue and scene state, the leader's sequence counter, heartbeats, and config sync (patch, groups, scenes), so every member holds a full copy.
- **Any node is a way in.** Input arriving at any member, whether network, USB, or its own web app over its own access point, is passed to the rest of the cluster over the link.
- **Relay:** a node beyond Wi-Fi range gets its data from its neighbours, hopping node to node with a configurable hop limit.
- **Fixed channel:** ESP-NOW uses the same radio channel as Wi-Fi. Every node and the production AP sit on one fixed 2.4 GHz channel, set in the cluster config, so the link keeps working on that channel when the AP disappears.
- **Airtime:** Wi-Fi, ESP-NOW and Bluetooth share one radio, so the link sends only changes at a capped rate. Measure the effect on fades in testing. Ethernet nodes make the best backbone because their radio carries no Wi-Fi.

**What keeps working when something fails**

| Failure | What still works |
| --- | --- |
| Production Wi-Fi or AP down | The cluster runs on over the link. The leader keeps playback; a phone on any node's own access point, or a laptop on USB or Ethernet into any node, controls the whole cluster |
| Lighting PC loses the network | If it has a direct cable (USB or Ethernet) to any node, Onyx keeps working: its sACN enters that node and travels the link to the rest |
| Leader dies | The next member by priority takes over within a few seconds with the current look and cue position, because every member already holds the state. Fades, cue delays and follows carry on with the time they had left; effects, submasters and parks carry over (0.23.0) |
| A member dies | The rest carry on. Lights only it could reach hold their last look, and the web app flags the gap |
| Nothing left but power | The leader runs stored scenes and cues; Companion or a phone on a node's access point still triggers them |

- **Recommended show setup:** the lighting PC wired (USB or Ethernet) into the booth node, every node on the cluster link, production Wi-Fi as the normal path. Lose the Wi-Fi and nothing visible changes.
- **No conflicts:** members send identical commands with the leader's sequence counter, so a light that hears two nodes gets duplicates, not conflicting commands. Phase 1 confirms how the bulbs treat repeats.
- **Coverage:** by default every member sends to every light. An optional per-node coverage list limits each node to nearby lights if overlapping nodes cost too much airtime.

**Power and mounting**

- Any node can run from a USB power bank. Pick one with a low-current or always-on mode (many shut off when the draw is light) and measure the runtime with a USB meter. If a battery dies, that node's lights hold their last look.
- Magnetic mounting is fine: magnets don't affect 2.4 GHz radio. Keep the antenna end of the board facing away from metal surfaces, which do cut range.

## Fixture profile and channel map

Each BR Mesh light is patched as a 5-channel fixture, so Onyx, the controller app or anything else that speaks sACN can drive it.

| Ch | Function | Range | Maps to |
| --- | --- | --- | --- |
| 1 | Dimmer | 0–255 | FastCon brightness 0–127; 0 = off |
| 2 | Red | 0–255 | Colour red |
| 3 | Green | 0–255 | Colour green |
| 4 | Blue | 0–255 | Colour blue |
| 5 | White | 0–255 | White mode, if the bulbs support it (to verify) |

- Fixture N starts at `start address + (N − 1) × 5`. One universe holds 102 lights.
- **DMX-style intensity:** the dimmer is the master for the whole fixture. Each colour channel (and white, amber or UV if a light has them) sets that emitter's own level, and output = dimmer × channel. With the dimmer up and every colour at zero, the light is off, exactly like a DMX LED fixture. White is its own fader whenever the light has a white LED.
- **Other emitters and strobe:** each driver declares what a light has (R, G, B, W, amber, UV, strobe), and its personalities only include channels the light really has. A strobe channel is passed to the light if the protocol supports it; otherwise the node simulates it only up to the rate the driver can actually deliver.
- Quantisation: 256 DMX steps map onto 128 FastCon brightness steps, so very low-level fades will show visible steps. Add a gamma curve in the node (configurable) so fades look even to the eye.

The patch records which driver each fixture uses. This 5-channel map is the BR Mesh driver's profile; other drivers define their own.

- **Personalities**, chosen per fixture in the patch: 5-ch (Dim, R, G, B, W) as the default; 4-ch (R, G, B, W, with level coming from the colour values); 1-ch (dimmer only, with a fixed colour set in the patch). The 1-ch mode lets a basic console run these as simple dimmers.
- **Dimmer curve** per fixture: linear, square law or S-curve, plus a minimum level so the bottom of a fade doesn't cut out early.
- **Identify:** flashes the light at full white until cancelled, from the web app, the API, or the controller app's patch view.
- **Onyx profile:** one fixture definition per personality, built once the channel map is final.

## Node control: API, stored scenes and web app

A node can run a small event on its own. Scenes and fades are stored on the board, Companion talks to it directly, and the built-in web app does for one node everything the controller app does.

**Standalone playback**

- Stored scenes on the board: fixture and group values, fade time, optional delay, fade curve.
- **Record from output:** capture whatever is lit right now (from Onyx, the app or the web faders) as a scene. Program in Onyx, then play back standalone.
- A simple cue list (GO, BACK, fade, delay, auto-follow), so a small event runs from one Companion button.
- A power-up scene, and "release" to hand control back to the network.
- Fades run on the node at the driver's real rate, so they're as smooth as the bulbs allow, with no network jitter.
- Saves to flash are batched so constant editing doesn't wear the flash out.

**API for Companion, OSC and scripts**

*(Built differently.)* The table that stood here gave addresses that were never built: the OSC
addresses have no `/aethernode` prefix, and several HTTP paths differ. The real routes, their
parameters and who may call them are in `docs/api.md`.

- HTTP calls that change settings carry the admin login; on a locked node, running the show carries the API token or the login. OSC listens on a
  configurable UDP port; it has no password and no list of allowed senders *(not built)*.
- The page's live state comes over a WebSocket on port 81, not `/ws`, for up to 3 pages at once.
- Companion uses its generic HTTP and OSC modules at first. A dedicated Companion module, with live feedback on button colours, comes later.

**Built-in web app**

Served from the board's own flash, with no internet or CDN needed. Laid out for a phone first, and every open device stays in sync over the WebSocket.

| Page | What it does |
| --- | --- |
| Live | Faders per fixture and group, colour wheel, swatches and white, all updating while you drag; grand master, blackout, park; shows which source controls each light |
| Scenes | Record from output, edit, set fades, recall; cue list with GO/BACK; choose the power-up scene |
| Patch | Add fixtures (driver, light ID, address, personality, group); auto-address; Pair lights finds unpaired bulbs and pairs them in a batch (see Pairing); **Find lights** steps through the IDs, flashing each light so you can name it by where it is |
| Groups | Create groups, add fixtures, group masters |
| Inputs | sACN universe and priority, Art-Net, USB, merge mode, source timeout, behaviour on signal loss |
| Network | Mode, IP, mDNS name, access point settings, signal strength |
| Status | Active inputs, packets/s, Bluetooth commands/s, queue depth, memory, temperature, uptime, reset reason, event log |
| System | Firmware upload, backup and restore config as JSON, reboot, factory reset, password |

- Keep the bundle small (Preact or plain JS, gzipped) so it fits the flash alongside the firmware.
- Patch, groups and scenes use the same JSON format as the controller app, so a show file can be pushed to a node or pulled from one.

**Pairing**

New lights are paired in batches, never one by one. When a bulb powers up unpaired, it advertises for a pairing window; that behaviour is in the bulb's firmware, which we can't change. What we control is the node's side: it listens all the time, so nothing is missed.

- **Continuous scan:** while Pair lights is open, the node lists every unpaired bulb it hears, with signal strength, and keeps the list updated.
- **Pair all:** pairs every bulb in the list to the site's mesh key in one go, back to back, well inside the pairing window.
- **Auto-pair mode:** pairs each new bulb the moment it appears. Plug in a whole string, walk away, come back to a paired rig.
- **After pairing:** each bulb gets the next free light ID and DMX address, then Find lights walks through them, flashing each one so you can name it by where it is.
- **Re-pairing:** a bulb already paired elsewhere needs its factory reset (usually a power-cycle sequence). A future relay driver could power-cycle a whole branch to reset and re-open the pairing window automatically.
- If a cluster is running, pairing happens on one node and the new lights sync to every member over the cluster link.

## Controller app spec

The app is the brain: it runs on the production PC, does all the fade calculations, and streams sACN to the nodes, or down USB when there's no network. You control it from any browser on the production network.

**Stack:** Node.js + TypeScript server, the [sacn](https://www.npmjs.com/package/sacn) npm package for output, WebSocket for live UI sync, and a browser front end (React or Svelte — not decided yet; ask AG). It runs as a local service, with one JSON show file per event.

**Patch and groups**

- Fixtures: name, driver, light ID, DMX address, node, location (Manger, Gate…).
- Groups: any set of fixtures, which a fixture can belong to more than one of. Each group has its own master fader.

**Live control**

- Faders per fixture and per group, updating while you drag.
- Colour picker (HSV wheel, plus swatches) and a white fader, also updating live.
- Grand master, blackout, and a "release" to return to the cue stack.

**Scenes and cues**

- Scenes: stored looks over any fixtures or groups, with their own fade-in and fade-out times.
- Cue list: GO / BACK, each cue with a fade time, delay and optional auto-follow.
- Fade engine: runs at a fixed rate (start at 30 Hz, configurable) with curve choice (linear or S-curve), crossfading between cues with no snap.

**Integration**

- HTTP + OSC API for Companion: GO, BACK, fire scene by name or ID, set a group level, blackout.
- Outputs unicast sACN to each node IP, at a configurable universe and priority, so it can share a node with Onyx using sACN priority.

**Nodes and transport**

- Discovers nodes by mDNS and ArtPoll, and shows each one's mode, signal, active source and firmware version.
- Clusters: shows every cluster and standalone node, patches each fixture to one cluster or one standalone node, and refuses a light assigned to two of them. It sets node roles, the preferred leader and the cluster's fixed channel.
- Pushes patch, groups and scenes to a node so it can run standalone, and pulls them back. Both use the node's JSON format.
- **USB mode:** sends to a node over USB serial instead of the network. It also receives sACN from Onyx on the laptop and relays it down the cable, so Onyx works with no network.
- Show files are saved automatically with dated backups, and the last show reopens on launch.

**Later (not v1):** simple effects (pulse, chase) limited by Bluetooth throughput, timecode.

## Reliability and failure behaviour

Every failure should leave the lights in a known, sensible state, never dark by surprise.

| Event | Node behaviour |
| --- | --- |
| Network source stops (PC, app, Onyx or network down) | Falls through to the next source by priority. With no source left: hold last look (default), or fade to a preset or to off after a set time |
| USB cable pulled | Same as above; the app warns at once and retries the port |
| Wi-Fi drops | Holds the look, reconnects automatically, and starts its own access point after the timeout if it can't |
| Node loses power or reboots | Power-up scene from config until a source arrives |
| Bluetooth command lost | The next change resends full state, and an idle air resends each settled light's value every 12-15 s to catch strays (0.24.0) |
| Two sources at once | Merged by priority (see Inputs and arbitration); the web app shows who is in control |
| A light driven by two nodes | Normal inside a cluster (identical commands). Across clusters or standalone nodes it's blocked in the patch; optionally a node listens for an outside node driving its light IDs and flags it |
| Firmware update fails | Dual-partition OTA rolls back to the previous firmware automatically |
| Config corrupt or invalid | Boots with safe defaults plus its own access point, and keeps the last good config for restore |

- **Network:** unicast sACN on the production SSID/VLAN (2.4 GHz for the dev boards), with a DHCP reservation for each node.
- **Watchdog:** *(built differently)* a software check restarts the node if its main loop stops for 20 seconds; a node on its own comes back to the show it had, and the power-up look covers a power cut.
- **Fallback:** keep the BR Mesh app until own-key pairing is proven and the system has run a full event. After that it isn't needed.

## Development practices

The core logic is tested on the PC with no hardware, every commit is built automatically, and every release is versioned and reproducible.

**Code structure**

- Keep the logic separate from the hardware. Merge, fades, curves, the scheduler, the channel map and the FastCon packet encoder are plain C++ with no ESP32 calls. Radio, network and flash access sit behind thin interfaces.
- One shared JSON schema (patch, groups, scenes, config), with a schema version number, used by the firmware, the web app and the controller app.

**Tests**

| Layer | Tool | What it covers |
| --- | --- | --- |
| Firmware logic | PlatformIO `native` environment + Unity | Merge and priority, fades and curves, scheduler fairness, channel mapping, FastCon packet bytes checked against captured real packets |
| Controller app | Vitest | Fade engine timing, cue list logic, sACN output, show file load and save |
| Web apps | Playwright | Key flows: patch a light, record a scene, fire a cue, on a phone-sized screen |
| Hardware | Manual checklist in `docs/hardware-test.md` | The Testing plan below, run before every release |

- **Simulator:** a fake driver that logs what would have been sent, so the web app and controller app can be developed without a board.

**CI (GitHub Actions, on every push and pull request)**

- Build the firmware for both boards (`esp32dev` and WT32-ETH01) and run the native tests, plain and with AddressSanitizer and UBSan (`native-asan`).
- Check the control page before it goes into the firmware: every script parses, and the page runs against a stand-in node (`firmware/web/test/page-test.mjs`).
- Lint, type-check and test the controller app; build the node web app and fail if the bundle goes over its size budget.
- Scan for committed secrets (mesh key, passwords, tokens).

**Versions and releases**

- Semantic versioning (`MAJOR.MINOR.PATCH`) across firmware, web app and controller app, shown in the web app and in `GET /api/status`.
- The API and the config schema carry their own version numbers. The firmware migrates an older config automatically and never silently drops settings.
- `CHANGELOG.md` in the Keep a Changelog format, updated with every change that matters.
- Tagged releases on GitHub with the firmware `.bin` files for each board attached, so a node can be updated from the web app's System page.

**Workflow and hygiene**

- `main` always builds and is always flashable. Work happens on short-lived branches merged by pull request, even when it's just you, so CI gates every change.
- Small commits with clear messages, plus a commit after each working step.
- Secrets live in `config/*.local.json` and are git-ignored. The repo ships only a template.
- Formatting is automatic: clang-format for C++, Prettier and ESLint for TypeScript.

**Docs in the repo**

- `README.md` (what it is, quick start), `docs/operator-guide.md` (one page for show day), `docs/api.md` (HTTP and OSC reference; there is no USB control), `docs/protocol-notes.md` (what we learned about FastCon timing).

## Licence

Use the **MIT licence**, with a `LICENSE` file in the repo from the first commit. It's the simplest permissive licence: anyone, including other churches and production teams, can use, modify and build on it, as long as they keep the copyright notice. It also matches the licence of the main code reference.

- **Apache-2.0** would also work. It adds an explicit patent grant, at the cost of more paperwork; it's overkill for this.
- **GPL-3.0** would force anyone shipping a modified version to publish their source. It's a fair choice if that matters, but it blocks use in closed products and makes contributions less likely.

**What the protocol references let us reuse** (checked 27 Nov 2026)

| Reference | Licence | What we can do |
| --- | --- | --- |
| [dennispg/esphome-fastcon](https://github.com/dennispg/esphome-fastcon) | MIT | Reuse code, keeping its copyright notice in `THIRD_PARTY.md` |
| [KDragon75/fastcon](https://github.com/KDragon75/fastcon) | None found | Read to understand the protocol, but don't copy its code; no licence means all rights reserved |
| [ArcadeMachinist/brMeshMQTT](https://github.com/ArcadeMachinist/brMeshMQTT) | None found | Same: reference only |
| [Mooody's protocol write-up](https://mooody.me/posts/2023-04/reverse-the-fastcon-ble-protocol/) | Article | Implement the documented protocol in our own code |

- Protocol facts (packet layout, byte order, brightness range) aren't copyrightable. Writing our own implementation from them is standard practice for reverse-engineered protocols.
- **Every dependency** gets its licence checked before it's added and recorded in `THIRD_PARTY.md`; prefer MIT, BSD or Apache. The ESP32 Arduino core is LGPL-2.1, and an open-source release with full source satisfies it.
- **Naming:** say the project "works with BR Mesh / FastCon lights", and don't put Broadlink or BR Mesh in the project name or logo.
- Not legal advice. If this ever becomes a product that's sold, have the licence choices checked.

## Build phases and milestones

Phase 1 is the gate: measure what the bulbs can actually take before building anything on top.

1. **Protocol proof.** Firmware sends on/off, brightness and colour to one light from serial commands, then to all lights. Also try pairing a factory-reset light to our own mesh key, so the BR Mesh app is never needed, then several at once. Measure how long a new bulb stays in pairing mode after power-up, and whether unpaired bulbs keep advertising until paired. Check how a bulb handles the same command arriving from two transmitters.
   - Done when: every light responds reliably; we've measured commands per second, latency and the ideal burst/gap timing; we know whether own-key pairing works and how a bulb is put into pairing mode.
2. **Node core.** sACN and Art-Net in, merge by priority, patch, the BR Mesh driver behind the driver interface, rate-limited scheduler, hold last look. Config hard-coded.
   - Done when: Onyx (or the sacn CLI) drives every light, and a 5 s fade on all lights looks acceptable.
3. **Node platform.** Config stored on the board; Ethernet, Wi-Fi and its own access point with fallback; mDNS; ArtPoll reply; OTA with rollback; watchdog; backup and restore; password.
   - Done when: a fresh board is set up from a phone without touching code, and pulling the network drops it into its own access point.
4. **Clusters and the cluster link.** ESP-NOW link, node roles, leader election and failover, config sync, relay between nodes, fixed channel, cluster key.
   - Done when: switching off the production AP changes nothing visible, killing the leader hands over within a few seconds, and a laptop on USB into any node controls every light.
5. **Node web app and API.** Live, Patch (with Find lights), Groups, Inputs, Network, Status and System pages; HTTP and OSC API; WebSocket.
   - Done when: a whole event can be patched and run from a phone, and a Companion button controls a light over both HTTP and OSC.
5. **Standalone playback.** Stored scenes, record from output, cue list, power-up scene, park.
   - Done when: with nothing but power connected, the node runs a show from Companion over its own access point.
6. **Controller app MVP.** Patch, groups, live faders and colour, scenes with fade times, sACN out, Companion API, node discovery.
   - Done when: a Companion button fires an app scene with a 3 s fade on a networked node.
7. **USB mode.** USB serial input on the node; USB output and the sACN-to-USB relay in the app.
   - Done when: with only a laptop and a USB cable, Onyx drives the lights through the relay.
8. **Controller app, full.** Cue lists, masters, multi-node patch, push and pull to nodes, show files with backups, multiple clients.
9. **Production hardening.** Port to the WT32-ETH01, enclosure, Onyx profiles, a 4-hour soak test, a configured spare, a one-page operator guide.

## Testing plan

Every test runs on the real BR Mesh bulbs. A test passes only when it works on the actual hardware, not just in code.

| Test | How | Pass when |
| --- | --- | --- |
| Throughput | Send a burst of changes to 1, 5 and all lights; log commands/s and delivery | The numbers are recorded and used as the scheduler's tuning |
| Fade smoothness | 1 s, 3 s and 10 s fades on 1 light, then on all lights | No flicker; stepping only at very low levels |
| Range | Walk the far group with the node in its real mount | Every light responds at its event position |
| Signal loss | Stop the app, pull the Ethernet or Wi-Fi, pull the USB, power-cycle the node | Falls through by priority or holds; power-up scene is correct; recovers on its own |
| Arbitration | Run node playback, the app and Onyx together at different priorities; then park a fixture | The highest priority wins with no flicker; park overrides all; the web app shows the right source |
| Connection modes | Boot with Ethernet, Wi-Fi, no network, and forced access point; then use only USB | Each mode comes up as specified and reaches the web app (or USB) within a minute |
| Standalone show | Only power connected; run a cue list from Companion over the node's own access point | The cues run with the right fades |
| Web app | Two phones and a laptop open at once on a weak signal | Faders update live on every device; nothing desyncs |
| Companion | Fire every scene and cue button over HTTP and OSC | The correct look lands with the right fade time |
| Multi-node | Two nodes, one light deliberately patched to both | The app blocks the patch |
| Updates and config | Interrupt an OTA update; restore a config backup onto a spare node | Rolls back cleanly; the spare runs the show |
| Soak | Run a cue loop for 4 hours | No hangs, no stuck lights, no memory growth |

## Info needed from AG

Phase 1 can't start until the first two items are in hand.

- [ ] BR Mesh mesh key (follow the esphome-fastcon README; Android methods work on the Samsung)
- [ ] Light inventory: count, light IDs, location of each, bulb model
- [ ] Confirm whether the bulbs are RGBW or RGB only
- [ ] Production PC operating system (where the controller app runs)
- [ ] Production network: SSID/VLAN for the nodes, and the IP range for reservations
- [ ] sACN universe to dedicate to BR Mesh, clear of Onyx's existing universes
- [ ] When to buy the WT32-ETH01 (needed by Phase 9)
- [ ] How many nodes per event, and roughly where each one mounts
- [ ] Node names and IP reservations on the production VLAN
- [ ] Which Onyx output to use for the nodes (sACN unicast or Art-Net) and its priority
- [ ] The Companion version on the production machine, for the HTTP and OSC setup
- [ ] Controller app front end: React or Svelte
