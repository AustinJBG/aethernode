# Phase 1: protocol proof — test procedure

Goal (SPEC, Build phases): every light responds reliably; we've measured commands per second,
latency and the ideal burst/gap timing; we know whether own-key pairing works and how a bulb is
put into pairing mode. Results go in `docs/phase1-results.md`.

## Before you start

1. Build and flash from `firmware/`: `pio run -e esp32dev -t upload`, then `pio device monitor`
   (115200 baud).
2. For lights already paired with the BR Mesh app, put that mesh key and their IDs in
   `config/lights.local.json` (git-ignored) and rebuild. For own-key pairing you don't need the
   app's key: see Pairing below.
3. Keep the BR Mesh app installed until own-key pairing is proven (SPEC fallback).

At boot the node prints its version, whether the mesh key is set (never the key itself), the light
list and the tunables.

## Serial commands

`<t>` is a light ID, a list like `1,2,5`, or `all` (the lights in the config plus any paired this
session).

| Command | What it does |
| --- | --- |
| `on <t> [bri]` | On at brightness 1-127, keeping the bulb's own colour |
| `off <t>` | Off |
| `bri <t> <1-127>` | Brightness only |
| `rgb <t> <r> <g> <b> [bri]` | Colour (0-255 each) at a brightness |
| `white <t> [bri]` | White mode (warm + cold LEDs, the app's captured payload) |
| `dmx <t> <dim> <r> <g> <b> [w]` | Through the 5-channel fixture map; sends only if the output changed |
| `burst <t> <rounds>` | Throughput: rounds of colour changes to each light, ending GREEN |
| `ramp <t> <ms> [hz]` | Offered load like a fade: brightness 1→127 at `hz` per light (default 30) |
| `sweep <t> <rounds> [pause_ms]` | `burst` over a grid of burst/gap values; each run ends GREEN or BLUE |
| `stop` | Abort a test and clear the queue |
| `newkey` | Make a new site mesh key (4 ASCII digits, like the app). Printed **once**: copy it into `meshKey` |
| `scan on/off` | Listen for unpaired bulbs; logs `SEEN`, `GONE` and `BACK` with timings, and sends a wake broadcast every second |
| `list`, `clear` | Unpaired bulbs heard so far, or forget them |
| `pair <#> [id]`, `pair all` | Pair bulb `#` from `list` (next free light ID by default), or every listed bulb |
| `autopair on/off` | Pair each new bulb the moment it's heard |
| `sniff on/off` | Log every FastCon advertisement heard (raw hex) |
| `seq [n]`, `seq lock`, `seq unlock` | Show or set the sequence number, or freeze it so every packet uses it |
| `gx`, `gx try <#>`, `gx kind/addr/sub <v>`, `gx on/off/rgb` | Group command experiment (0.34.0): one packet for every bulb; see `protocol-notes.md` |
| `tune` | Show tunables. Radio: `dur`, `gap`, `imin`, `imax`, `repeat`, `minint`, `tx`, `advlen esphome/strict`. Pairing: `wake` (ms, 0 = off), `pairms`, `pairint`, `gonems`, `group`. Idle: `keep` (ms, 0-60000, 0 = off; how often a settled bulb gets its value again when nothing else is sent, 12000 by default from 0.24.0) |
| `status`, `stats reset`, `verbose on/off`, `lights 1,2,3`, `key <8 hex>`, `help` | |

Every throughput test prints one `RESULT,...` CSV line: lights, values offered/sent, transmissions
(incl. repeats), superseded (stale values dropped), elapsed ms, sends/s, values/s, per-light update
rate, latency (value set → first transmission starts) min/avg/max, and the tunables used.

**What the node can't measure:** BLE advertising has no acknowledgement, so delivery is checked by
eye. That's why every test ends on a known colour. Latency is the queueing delay up to the moment
the packet goes on air; the bulb's own reaction time is on top (film the bulb next to the serial
monitor at 240 fps if we need it).

## Steps: control and throughput

1. **One light, basics.** `on 1`, `off 1`, `bri 1 20`, `bri 1 127`, `rgb 1 255 0 0`, `rgb 1 0 255 0`,
   `rgb 1 0 0 255` (check byte order: red really is red), `white 1`, `dmx 1 255 0 0 0 255`.
   Note anything that doesn't do what it says.
2. **Packet length A/B.** Repeat a few of step 1 with `tune advlen strict`, then go back with
   `tune advlen esphome`. Note whether both work.
3. **All lights.** Same with `all`, then `rgb all 255 0 0`. Every light must respond.
4. **Throughput, defaults** (dur 50, gap 10): `burst 1 20`, `burst 1,2,3,4,5 10`, `burst all 10`.
   After each, count lights not GREEN.
5. **Find the fastest reliable timing:** `sweep all 10 8000`. During each pause count lights on the
   wrong colour. Then try `tune repeat 2` with the fastest good run, and `tune imax 0x20`.
6. **Fade load:** with the chosen timing, `ramp 1 3000 30` and `ramp all 3000 30`. Watch for
   flicker or stepping; note per_light_hz.
7. **Range:** repeat step 4 from the far group's position (about 100 ft).

## Steps: pairing (own mesh key)

Facts we're starting from (KDragon75/fastcon's notes): an unpaired bulb advertises an identity
packet for a short window after power-up; the pair command carries its device ID, a light ID, a
group and the new key; there's no known acknowledgement; and the bulb usually needs a power-cycle
before it obeys the new key.

1. **Make the site key:** `newkey`, then copy the printed hex into `meshKey` in
   `config/lights.local.json` straight away. (Already have one? `key <hex>` instead.)
2. **Factory-reset one bulb** (usually a power-cycle sequence: check the bulb's manual or the app)
   so it's unpaired. Note exactly what sequence worked.
3. **Measure the pairing window:** `scan on`, then power the bulb on. Note the `SEEN` line, then
   leave it alone. The `GONE` line gives `advertised_ms`: how long it stays in pairing mode.
   No `GONE` after a minute or so means unpaired bulbs keep advertising until paired. Power-cycle it
   and check `BACK` gives about the same window. Try `tune wake 0` too: does it still advertise
   with no wake broadcast?
4. **Pair it:** power it on again, then `list` and `pair 0` within the window. Watch the bulb (the
   app's bulbs blink when they accept). The `PAIR end` line says whether it was still advertising
   at the end; it should stop if it took the key.
5. **Control it:** power-cycle the bulb, then `on <id>`, `rgb <id> 255 0 0`, `off <id>`. If it doesn't
   respond, try again without the power-cycle and note which one worked.
6. **Batch:** factory-reset three or more bulbs, `scan on`, power them all on together, `pair all`.
   Count how many paired. Then try `autopair on` and power on another batch.
7. **Sniff (optional):** `sniff on` while the BR Mesh app pairs or controls a bulb shows the app's
   real packets, including the packet length it uses (`len=` and the AD length byte).

## Steps: duplicate commands (two transmitters)

Inside a cluster every member sends identical packets with the leader's sequence number, so we
need to know how a bulb treats them. Use the same mesh key on both boards.

1. **Same sequence, one board:** `seq 100`, `seq lock`, `rgb 1 255 0 0`, then `rgb 1 0 0 255`.
   If the bulb stays red, it ignores a second packet with a sequence number it has already seen.
   `seq unlock` afterwards.
2. **Identical packets, two boards:** on both, `seq 100` and `seq lock`. Send `rgb 1 0 255 0`
   from both at roughly the same time, several times. The light should simply go green with no
   flicker.
3. **Same command, different sequence numbers:** `seq unlock` on both, send `rgb 1 255 0 255`
   from both. Note any flicker or double response.
4. **Conflicting commands:** board A `rgb 1 255 0 0`, board B `rgb 1 0 0 255` at the same moment.
   Note which wins and whether it flickers (this is what the cluster design avoids).
5. **Throughput with two senders:** `burst all 10` on both boards at once; count lights not GREEN.

Record everything in `docs/phase1-results.md`; the chosen defaults go into `BrMeshTunables` and
`PairingTunables`.
