# Phase 2 (node core): progress

Built ahead of Phase 1's results, on branch `phase2-core-logic`, only the parts that don't depend
on how the bulbs behave. Nothing here is wired into the firmware yet; merge after Phase 1 is done.

## Done (pure logic, native tests)

| Piece | File | Notes |
| --- | --- | --- |
| sACN receiver | `aether/sacn.*` | E1.31 data packets, preview and stream-terminated flags, start code 0xDD, out-of-order sequence check, multicast address |
| Art-Net | `aether/artnet.*` | ArtDmx, ArtPoll, ArtPollReply (239 bytes). OEM code is a placeholder |
| Patch | `aether/patch.*` | 5/4/1-channel personalities, overlap and double-patch checks, auto-address, dimmer curves (linear, square, S) with a minimum level |
| Merge | `aether/merge.*` | Per-fixture priority, LTP with HTP-dimmer option, per-address priority, 2.5 s drop-out, stream terminated, crossfade on handover, hold last look, park, grand master and blackout after the merge |

## Waiting on Phase 1

- Scheduler defaults (burst length, gap, repeat, per-light interval) for the driver.
- White: whether W can mix with RGB, which changes `mapBrMesh5ch`.
- Where the gamma curve goes: the curve is applied to the dimmer in the patch; very low levels
  still step because FastCon has 128 brightness levels.

## Still to build in Phase 2

- Wi-Fi bring-up with the config hard-coded, UDP receive for sACN and Art-Net, and the ArtPoll reply.
- Wiring: receiver -> merger -> BR Mesh driver, ticking at the driver's rate.
- Done when (SPEC): Onyx or the sacn CLI drives every light, and a 5 s fade on all lights looks acceptable.

## Decisions to check with AG

- Crossfade on handover is applied whenever control changes, including a higher-priority source
  taking over (default 1 s, 0 = snap). SPEC only requires it when a source drops out.
- Art-Net port-address N maps to sACN universe N+1 (Onyx's convention).

## Standalone node (branch `standalone-node`)

Built on top of this branch: the Phase 2 wiring plus the parts of Phase 3 needed to run with no
computer. See `docs/standalone-setup.md`.

- Settings on the board (NVS, JSON), the setup page and JSON API, Wi-Fi with access-point
  fallback and captive portal, mDNS, Ethernet on the WT32-ETH01 build.
- sACN and Art-Net over UDP -> merger -> BR Mesh driver (`aether/node_core.*`), ArtPoll reply.
- BOOT button: pairing mode, access point, network reset (`aether/button.*`).
- Not yet: OTA, watchdog, backup/restore, Find lights, multicast on Wi-Fi (never, by design).

Decisions to check with AG:

- SPEC's "hold BOOT at power-up" can't work (the ESP32 enters its firmware loader), so a 3 s hold
  while running starts the access point instead.
- The 10 s hold resets only network settings and passwords, keeping the mesh key and lights, so a
  reset never means re-pairing the rig.
- Each board makes its own access-point password at first boot (0.19.15; before that it was `aethernode` on every node).
- The node sends nothing to a light until a source has controlled it, so a restart with no
  console doesn't switch the rig off. SPEC's power-up scene replaces this later.
