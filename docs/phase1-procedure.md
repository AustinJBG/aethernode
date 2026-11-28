# Phase 1: protocol proof — test procedure

Goal (SPEC, Build phases): every light responds reliably, and we've measured commands per second,
latency and the ideal burst/gap timing. Results go in `docs/phase1-results.md`.

## Before you start

1. Fill in `config/lights.local.json` (git-ignored): the mesh key and each light's ID.
2. Keep the BR Mesh app installed and paired (SPEC fallback).
3. Build and flash: `pio run -e esp32dev -t upload`, then `pio device monitor` (115200 baud), run from `firmware/`.

At boot the node prints its version, whether the mesh key is set (never the key itself), the light
list and the tunables.

## Serial commands

`<t>` is a light ID, a list like `1,2,5`, or `all` (the lights in the config).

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
| `tune` | Show tunables; `tune dur 35`, `tune gap 2`, `tune imin 0x20`, `tune imax 0x20`, `tune repeat 2`, `tune minint 0`, `tune tx 7` |
| `status`, `stats reset`, `verbose on/off`, `lights 1,2,3`, `key <8 hex>`, `help` | |

Every test prints one `RESULT,...` CSV line: lights, values offered/sent, transmissions (incl.
repeats), superseded (stale values dropped), elapsed ms, sends/s, values/s, per-light update rate,
latency (value set → first transmission starts) min/avg/max, and the tunables used.

**What the node can't measure:** BLE advertising has no acknowledgement, so delivery is checked by
eye. That's why every test ends on a known colour. Latency is the queueing delay up to the moment
the packet goes on air; the bulb's own reaction time is on top (film the bulb next to the serial
monitor at 240 fps if we need it).

## Steps

1. **One light, basics.** `on 1`, `off 1`, `bri 1 20`, `bri 1 127`, `rgb 1 255 0 0`, `rgb 1 0 255 0`,
   `rgb 1 0 0 255` (check byte order: red really is red), `white 1`, `dmx 1 255 0 0 0 255`.
   Note anything that doesn't do what it says.
2. **All lights.** Same with `all`, then `rgb all 255 0 0`. Every light must respond.
3. **Throughput, defaults** (dur 50, gap 10): `burst 1 20`, `burst 1,2,3,4,5 10`, `burst all 10`.
   After each, count lights not GREEN.
4. **Find the fastest reliable timing:** `sweep all 10 8000`. During each pause count lights on the
   wrong colour. Then try `tune repeat 2` with the fastest good run, and `tune imax 0x20`.
5. **Fade load:** with the chosen timing, `ramp 1 3000 30` and `ramp all 3000 30`. Watch for
   flicker or stepping; note per_light_hz.
6. **Range:** repeat step 3 from the far group's position (about 100 ft).
7. Record everything in `docs/phase1-results.md`, and the chosen defaults go into `BrMeshTunables`.
