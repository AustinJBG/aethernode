# Running a node on its own

How to set up an AetherNode, pair lights and drive them from Onyx with no computer plugged into
the node. Built ahead of Phase 1's results (branch `standalone-node`): own-key pairing still has
to be proven on a real bulb.

## 1. First power-up

A new node has no Wi-Fi settings, so it starts its own Wi-Fi network straight away.

1. Power the node from any USB supply.
2. On your phone, join the Wi-Fi network named **aethernode-xxxx** (the last four characters are
   from the board's MAC address). Password: **aethernode**.
3. The setup page should open by itself. If it doesn't, browse to **http://192.168.4.1**.

## 2. Join the production network (optional)

On the setup page, under **Network**: tap **Scan**, pick the network, type its password and tap
**Save and restart**. The node restarts and joins it; browse to **http://aethernode-xxxx.local**
(or the node's IP from your router) to get back to the page.

If the network isn't there at power-up, the node keeps trying for 30 seconds and then starts its
own access point again, so you can always reach it. It looks for the Wi-Fi again every minute.

Set an **admin password** under **Security** before the node goes on a shared network. Without
one, anyone on the network can change its settings.

The WT32-ETH01 build joins a wired network on its own (DHCP): plug in Ethernet and find it at
http://aethernode-xxxx.local.

## 3. Pair lights

1. Press the **BOOT** button once (or **Start pairing** on the setup page). The blue LED blinks
   twice a second: the node is listening for 5 minutes.
2. Power on the new bulbs. Each one the node hears is paired to the site's mesh key and added as
   the next light: light 1 on DMX 1-5, light 2 on 6-10 and so on.
3. New bulbs obey straight away (no power-cycle was needed on the first one).
4. Press BOOT again to stop, or let it time out.
5. On the setup page, tap **Flash** next to each light to find it, then tap its name to say where
   it is.

A bulb that was paired somewhere else needs a factory reset first (usually a power-cycle
sequence: see the bulb's manual).

## 4. Run a show from the node (no console)

The control page has five tabs: **Live**, **Scenes**, **Cues**, **Lights** and **Setup**.

- **Live:** a dimmer, colour and white control for every light and for all lights at once, a
  master, **Blackout** and **Release to network**. **Park** pins a light at its current look over
  every input (Onyx included) until you unpark it.
- **Scenes:** set a look (in Live, or from Onyx) and tap **Record**. **Go** recalls a scene with
  its fade; **Update** records over it; **At power-up** makes it the look the node starts with
  after a power cut.
- **Cues:** a cue list built from scenes, each with its own fade, delay and optional follow (run
  the next cue by itself). Big **GO** and **BACK** buttons at the top. Remember **Save cue list**.

The node's playback sits *under* the network: as soon as Onyx sends, Onyx is in control; when it
stops, control comes back to the node's playback. **Release to network** stops the node's
playback altogether.

Scenes and cues are stored on the board and survive a restart.

## 5. Companion

Use Companion's **Generic HTTP** module and send **POST** requests to the node:

| Button | URL |
| --- | --- |
| GO / BACK | `http://aethernode-xxxx.local/api/cue/go`, `.../api/cue/back` |
| Jump to cue 3 | `.../api/cue/3/go` |
| Scene 2 with a 3 s fade | `.../api/scene/2/go?fade=3` (leave out `fade` for the scene's own) |
| Light 1 to half, red | `.../api/fixture/1?dim=128&r=255&g=0&b=0&fade=1` (`all` for every light) |
| Master to 80% | `.../api/master?value=0.8` |
| Blackout on / off | `.../api/blackout?on=1`, `...?on=0` |
| Park / unpark light 4 | `.../api/park/4?dim=255&w=255`, `.../api/unpark/4` |
| Release to network | `.../api/release` |
| Flash light 4 | `.../api/identify/4` |

Each scene's number is shown under its name in the Scenes tab. Once an admin
password is set, add `&token=...` (or `?token=...`) with the API token from **Setup > Security**.
OSC isn't built yet.

## 6. Onyx

- Output **sACN** to the node's IP (unicast), on the node's universe (1 unless you changed it
  under **Input**). Art-Net also works: Onyx's Art-Net universe 0 is the node's universe 1.
- Each light is a 5-channel fixture: **Dimmer, Red, Green, Blue, White**, starting at the address
  shown on the setup page.
- When Onyx stops sending, the lights hold their last look.

## BOOT button

| Do this | What happens |
| --- | --- |
| Press | Pairing mode on or off |
| Hold 3 s, then let go (LED stays on after 3 s) | Start the node's own access point now |
| Hold 10 s (LED flickers fast) | Reset the network settings and passwords, then restart. Lights and the mesh key are kept |

Don't hold BOOT while plugging the node in: that starts the ESP32's firmware loader instead.

## Status LED (blue)

| LED | Meaning |
| --- | --- |
| Short blink every 2 s | On the network, no lighting data |
| Double blink every 2 s | Running its own access point |
| Slow blink, once a second | Joining the network |
| Mostly on | Receiving sACN or Art-Net |
| Steady blink, twice a second | Pairing mode |
| Fast flicker | Sending pairing packets to a bulb |
| Quick flash | A command went out to a light |

## USB console

Still there for testing (115200 baud). New commands: `net` (mode and IP), `config` (settings,
secrets left out), `wifi <name> <password>` (join a network; no spaces in the name),
`pairmode on/off`, `go <scene>`, `cue go`, `cue back` and `release`.
