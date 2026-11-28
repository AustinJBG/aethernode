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
- Sequence number counts 0..254 then wraps to 1. Repeats of the same value reuse the same packet.
- **Open question:** esphome-fastcon declares the manufacturer-data AD length as payload + 2, one less
  than the strict BLE length (payload + 3). We copy that because it's confirmed working; test the
  strict length on our bulbs.

## Timing

esphome-fastcon defaults: advertise 50 ms per command, 10 ms gap, interval 0x20–0x40 (20–40 ms).
Its README suggests 35 ms / 2 ms gap / interval 0x20 / repeat 2 as a fast setting. The ESP32 stack
rejects intervals below 0x20. Our measured values: see `docs/phase1-results.md`.
