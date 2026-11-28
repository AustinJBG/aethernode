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
3. **Power-cycle the bulbs** once they're paired, so they take the new key.
4. Press BOOT again to stop, or let it time out.
5. On the setup page, tap **Flash** next to each light to find it, then tap its name to say where
   it is.

A bulb that was paired somewhere else needs a factory reset first (usually a power-cycle
sequence: see the bulb's manual).

## 4. Onyx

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
secrets left out), `wifi <name> <password>` (join a network; no spaces in the name) and
`pairmode on/off`.
