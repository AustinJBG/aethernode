# FastCon / BR Mesh protocol notes

What we've learned about the protocol and its timing. Facts only; sources in brackets.

## Packet (from esphome-fastcon, MIT)

- Commands are BLE non-connectable advertisements, manufacturer data with company ID 0xfff0.
- Single-light command: 12-byte inner payload `[2 | (len+1)<<4, light id, light data...]`, wrapped in a
  4-byte header (forward bit, command type 5, sequence, "safe key" = mesh key byte 3, checksum),
  header XORed with 5e 36 7b c4 and payload XORed with the mesh key, then RF framing (71 0f 55,
  address C1 C2 C3, bit reversal, CRC-16), BLE whitening (seed 0x25), and the last 24 bytes sent.
- Light data: `00` = off; `80|bri` = on keeping colour; `80|bri, B, R, G, warm, cold` = colour or
  white. Brightness is 0–127; colour byte order is blue, red, green.
- White mode payload `ff 00 00 00 7f 7f` was captured from the app (esphome-fastcon).
- **Tested 2026-11-28 on light C-2 (LED test):** red, green and blue work, and white made from RGB
  works. Warm-only, cold-only and the app's warm+cold white did nothing, and a colour command with
  the warm/cold bytes non-zero was dropped completely (the light kept its last colour).
  **Correction, same day:** a white-mode command at brightness x with warm=cold=0x7f (the app's
  white) does give a neutral white on C-2, so it has white LEDs; RGB white looks slightly purple.
  The bulb is colour mode or white mode, never both in one command. The node's default (Auto)
  sends white mode for white alone and folds W into RGB as a pastel when a colour is set.
- **Blink test, 2 Hz:** some changes were missed with each value sent once for 50 ms at a 20-40 ms
  advertising interval (1-2 advertising events). Now the interval is fixed at 20 ms (2-3 events
  per burst) and settled values are resent after 120 ms and 1 s (while other lights keep changing,
  a resend that is 300 ms overdue takes one slot in four). Still to measure: which blink
  rate stays clean with these, and whether a longer send time beats the resends.
- Sequence number counts 0..254 then wraps to 1. Repeats of the same value reuse the same packet.
- **Open question:** esphome-fastcon declares the manufacturer-data AD length as payload + 2 (0x1A),
  one less than the strict BLE length (payload + 3, 0x1B). A capture of the app's packets shows
  0x1B (and flags 0x02, where we send 0x06). We default to esphome's because it's confirmed working;
  `tune advlen strict` A/B tests the other.

## Pairing (from KDragon75/fastcon's notes; no licence, so facts only, no code)

- Our encoder reproduces two of the app's captured packets byte for byte (tests in
  `firmware/test/test_fastcon`): the scan/wake broadcast and a provision command.
- **Scan/wake:** command type 0, 12 zero data bytes, no key: data XORed with the default key
  5e 36 7b c4, safe key 0xff, forward off. The app sends these repeatedly while pairing.
- **Unpaired bulb identity advertisement:** manufacturer data `F0 FF` + 16 bytes; bytes 4–9 are the
  bulb's 6-byte device ID and the last 4 are the default key. The first 4 and bytes 10–11 are unknown.
- **Provision (pair):** command type 2, forward off, encrypted with the default key (safe key 0xc4).
  Data: `device_id[6] light_id group_id new_mesh_key[4]`.
- The app's keys are four ASCII digits (e.g. "2907" = 32 39 30 37); `newkey` makes keys the same way.
- No acknowledgement is known. The bulb blinks when it accepts, and usually needs a power-cycle
  before it obeys the new key.
- The bulb only accepts pairing in a window after power-up. Its length is one of our Phase 1
  measurements.

## Group commands (experiment, 0.33.x)

A fade over N bulbs takes N packets (about 23 ms each), so each bulb gets about 5 updates a second
with 8 bulbs. If the bulbs accept one packet for their whole group, a fade where every bulb has the
same value could go out as one packet. Bulbs are paired with group ID 1 (`pairGroup`, provision
byte 7), so they hold a group ID, but no public source documents a group or broadcast command:
KDragon75/fastcon calls group behaviour "not fully mapped", and esphome-fastcon and brMeshMQTT
only use the single-light command (kind 2 + light ID).

The console command `gx` sends a type-5 control command with the single command's two layout bytes
swapped: the low nibble of the first data byte ("kind", 2 for a single light) and the byte after it
(the address, the light ID for kind 2). `gx` lists 14 numbered candidates; `gx try <#>` sends one of
them red (three copies, each with its own sequence number). "group" means the pairing group ID
(`tune` shows it as `group=`; 1 unless changed in Settings).

| # | kind | address | idea |
|---|------|---------|------|
| 1 | 4 | group | group control with the group ID where the light ID goes |
| 2 | 4 | 0 | "all" as 0 |
| 3 | 4 | 0xff | "all" as 0xff |
| 4 | 2 | 0 | single command to light 0 |
| 5 | 2 | 0xff | single command to light 255 |
| 6-11 | 3, 1, 0, 5, 6, 8 | group | other kinds |
| 12-14 | 3, 1, 0 | 0xff | other kinds, "all" |

Kind 2 with the group ID is left out: it is the ordinary command to the light whose ID is 1.

### Test procedure (USB console, about 10 minutes)

Use a node whose lights are paired (all with the same pairing group), on the USB console at 115200.

1. `status`: the mesh key is `set` and `lights:` lists every bulb (if not, `lights 1,2,3,...`).
   `tune` shows `group=1` on the pairing line.
2. `rgb all 0 0 255`: every bulb goes blue. Wait until they all have.
3. `gx try 1`, then watch the bulbs for 2 seconds.
   - Nothing changes: the bulbs ignore that layout.
   - Every bulb goes red: that layout is a group (or broadcast) command. Note the number.
   - Some go red, or something else happens (another colour, a blink, off): note what, and which
     bulbs. If a bulb blinks the way it does when it is paired, stop and note it; at worst it needs
     resetting and pairing again.
4. Repeat 2 and 3 for `gx try 2` up to `gx try 14`.
5. If a number turned every bulb red, also try with that layout (`gx try <#>` sets it):
   `gx off` (all go off), `gx on 40` (all on, dim), `gx rgb 0 255 0` (all green). Then
   `gx addr 2` and `gx rgb 255 255 0`: if the bulbs still change, the address is not the group (the
   command is a broadcast to the whole mesh); if they don't, it is the group.
6. Optional, only if none worked: repeat steps 2-3 for candidates 1-3 after `gx sub 1`, then `gx sub 0`
   again (the header's low nibble; 0 for every light command we send).

7. If a layout works, turn group send on with it (0.35.0) and fade all the bulbs together:
   `tune gsend <kind>` and `tune gaddr <address>` (the kind and address `gx` printed for that
   number; for candidate 1, `tune gsend 4` and `tune gaddr 1`). Then fade every bulb from the
   control page (a group master or a cue). `tune` shows `group send: on ... (N sent)`, and N should
   climb during the fade. Compare the fade with `tune gsend off`. This lasts until the node restarts
   or the settings change; to keep it, set `bulbGroupSend`, `bulbGroupKind` and `bulbGroupAddr`
   (docs/api.md).

Group send only replaces a packet when every bulb this node drives is due the same value (or
already has it). Bulbs at different levels or colours still get one packet each, and refreshes and
keep-alives stay single packets. The group packet reaches every bulb paired into the group, so turn
it on only where this node drives all of them (not where cluster members share one pairing group's
bulbs between them).

Send the results back (the numbers and what each did); they go in the table below.

### Results

Not run yet.

## Sequence numbers and duplicates

- Unknown so far whether a bulb ignores a packet whose sequence number it has just seen. Phase 1
  tests it (`seq lock`); clusters depend on the answer.

## Timing

esphome-fastcon defaults: advertise 50 ms per command, 10 ms gap, interval 0x20–0x40 (20–40 ms).
Its README suggests 35 ms / 2 ms gap / interval 0x20 / repeat 2 as a fast setting. The ESP32 stack
rejects intervals below 0x20. Our measured values: see `docs/phase1-results.md`.
