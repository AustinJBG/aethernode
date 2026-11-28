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

- Factory-reset sequence that worked:
- Pairing window (`advertised_ms` from GONE), with and without wake broadcasts:
- Does an unpaired bulb keep advertising until paired?
- Single bulb paired to our own key? Power-cycle needed before control?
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
- [ ] Own-key pairing works (or we know why not)
- [ ] We know how a bulb is put into pairing mode
