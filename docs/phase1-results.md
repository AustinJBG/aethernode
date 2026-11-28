# Phase 1 results

Not measured yet. Fill in from the `RESULT,...` lines and visual checks (procedure in
`docs/phase1-procedure.md`).

- Date, board, firmware version:
- Bulbs (count, model, RGB or RGBW):
- Node position and distance to the furthest light:

## Basics (one light, then all)

| Command | Works on one light | Works on all | Notes |
| --- | --- | --- | --- |
| on / off | | | |
| brightness | | | |
| rgb (byte order) | | | |
| white mode | | | |

## Throughput

| Lights | dur ms | gap ms | interval | repeat | sends/s | per-light Hz | latency avg/max ms | Lights missed |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |

## Packet length A/B

| advlen | Works? | Notes |
| --- | --- | --- |
| esphome (0x1A) | | |
| strict (0x1B) | | |

## Pairing

- Factory-reset sequence that worked: none needed for a new bulb. AG: "plugged it in and boom": a new bulb pairs the moment it's powered on with pairing mode running. The reset sequence for a bulb paired elsewhere is still unknown.
- Pairing window (`advertised_ms` from GONE), with and without wake broadcasts: not measured yet. The first bulb was heard only once (RSSI -80 dBm, far from the node) and paired on that single advert, so `advertised_ms=0`. Re-measure with a bulb near the node.
- Does an unpaired bulb keep advertising until paired?
- Single bulb paired to our own key? **Yes** (2026-11-27). Node aethernode-aa34 (ESP32-WROOM-32 DevKit, `standalone-node` firmware 5950866) with a key it generated itself. Bulb `ec0bf10d9f4a` was paired as light 1 by pairing mode (auto-pair), then flashed full white on command from the setup page (Flash = park at dim 255, W 255). The BR Mesh app was never used. Power-cycle needed before control: AG didn't report a separate power-cycle after pairing (plugged in, paired, Flash worked), so it looks like none is needed. Confirm on the next bulb.
- Batch: bulbs powered on together / paired:
- Autopair:

## Duplicate commands

| Test | Result |
| --- | --- |
| Same sequence, different command, one board | |
| Identical packets from two boards | |
| Same command, different sequence, two boards | |
| Conflicting commands, two boards | |
| Burst from two boards at once | |

## Chosen defaults

- Burst length, gap, interval, repeat, per-light minimum interval:
- Why:

## Fades (ramp)

## Done-when check

- [ ] Every light responds reliably
- [ ] Commands per second measured
- [ ] Latency measured
- [ ] Ideal burst/gap timing chosen
- [x] Own-key pairing works (or we know why not): yes, first bulb, 2026-11-27
- [x] We know how a bulb is put into pairing mode: a new bulb is in pairing mode when first powered on (reset for already-paired bulbs still to find)
