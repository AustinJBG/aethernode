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

## Sequence numbers and duplicates

- Unknown so far whether a bulb ignores a packet whose sequence number it has just seen. Phase 1
  tests it (`seq lock`); clusters depend on the answer.

## Timing

esphome-fastcon defaults: advertise 50 ms per command, 10 ms gap, interval 0x20–0x40 (20–40 ms).
Its README suggests 35 ms / 2 ms gap / interval 0x20 / repeat 2 as a fast setting. The ESP32 stack
rejects intervals below 0x20. Our measured values: see `docs/phase1-results.md`.
