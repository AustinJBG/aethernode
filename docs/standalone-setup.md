# Running a node on its own

How to set up an AetherNode, pair lights and drive them from Onyx with no computer plugged into
the node. Built ahead of Phase 1's results (branch `standalone-node`): own-key pairing still has
to be proven on a real bulb.

## 0. Flashing a board

Each release comes in two files per board (`esp32dev` is the USB ESP32 DevKit, `wt32-eth01` the
Ethernet board):

| File | For |
| --- | --- |
| `aethernode-<version>-<board>.bin` | A new or reused board, over USB. The full image, flashed at 0x0 |
| `aethernode-<version>-<board>-ota.bin` | Updating a node that's already running, over Wi-Fi |

A USB install starts the node fresh: its Wi-Fi, passwords, lights and mesh key are erased. To move
a node's setup onto the new firmware, download a backup first (section 5) and restore it after, or
update over Wi-Fi instead, which keeps everything.

**Web installer** (Chrome or Edge on a computer): open https://austinjbg.github.io/aethernode/.

1. Pick the board.
2. Plug it in over USB. A WT32-ETH01 has no USB: wire a 3.3 V USB-serial adapter (TX to RX, RX to
   TX, GND, power) and connect IO0 to GND before powering it. If no port appears, install the USB
   driver for the board's chip (CP210x or CH340).
3. Click **Install**, pick the port, then **Install AetherNode**. About a minute. If it can't
   connect, hold **BOOT** while you click Install.
4. Unplug it (WT32-ETH01: take IO0 off GND) and power it up: it starts its own Wi-Fi, so carry on
   with section 1.

**Script** (no Chrome, or offline): download the full image and `flash.ps1` or `flash.py` from the
GitHub release, install Python and esptool (`py -m pip install "esptool>=4.7,<5"`), find the port
(Windows: Device Manager > Ports), then:

```powershell
.\flash.ps1 .\aethernode-<version>-esp32dev.bin COM5
```

or `python flash.py aethernode-<version>-esp32dev.bin COM5` (Linux: `/dev/ttyUSB0`). `-Erase`
(`--erase`) wipes the whole flash first, looks and cues included. Both refuse the `-ota` file.

**Over Wi-Fi:** easiest is **Setup > System > Updates > Check for updates**, then **Install**:
the node downloads the newest release itself (section 5). Or, on **Setup > System > Firmware**,
choose the `-ota.bin` file and tap **Update** (or **Update all nodes**, section 5). From a
terminal or script:

```powershell
curl.exe -u admin:<admin-password> -F firmware=@aethernode-<version>-esp32dev-ota.bin http://<node-ip>/api/update
```

With no admin password set, leave out `-u` (section 5). The file has to be
sent as a form (`-F`, as above): the node refuses anything else at that address, and refuses an
upload from someone not logged in before reading it, so curl may report the refusal or a reset
connection.

The node needs an admin password for this: with none set it only takes firmware over its own
access point (`http://192.168.4.1/api/update`, no `-u`). A file built for the other board is the
wrong one: pick the file for the node's board.

**Mesh key.** Release images carry no mesh key. Aputure lights don't need one; for BR Mesh bulbs,
restore a backup from a node that has the key, or type `newkey` on the USB console (115200 baud)
to make one. The key is saved on the board at once. On a node that already has lights paired,
`key` and `newkey` ask for the word `confirm`, because the bulbs stop answering to the old key.

## 1. First power-up

A new node has no Wi-Fi settings, so it starts its own Wi-Fi network straight away.

1. Power the node from any USB supply.
2. On your phone, tablet or laptop, join the Wi-Fi network named **aethernode-xxxx** (the last four
   characters are from the board's MAC address; a cluster member's is **AetherNode <cluster>**). The
   password is **aethernode** on every node (0.30.1; from 0.19.15 to 0.30.0 each board made its own,
   which a node set up then keeps until you change it on Setup).
3. The setup page opens by itself (the "sign in to network" page on a phone). If it doesn't, browse
   to **http://192.168.4.1**: on the node's own Wi-Fi that address never changes.
4. Set an admin password (Setup > Security) before the show. Anyone who knows the default Wi-Fi
   password can join the node's own Wi-Fi; with an admin password set they can't change anything.
5. To put it on your network, pick the Wi-Fi under Setup > Network. In a browser the page then
   follows the node to its new address. A phone's sign-in window can't: it closes (or stops) when the
   node leaves its own Wi-Fi, 30 s after joining. So the page tells you beforehand where to go: open
   **http://aethernode-xxxx.local** in the phone's browser (or the address the page shows, on an older
   phone that can't open .local names).

**Already have a node running?** Skip the access point: power the new node up near it, and on the
running node's page open **Setup > Nodes > New nodes nearby**. The new node shows up within a few
seconds with a six-digit code; its own page (or its setup access point) shows the same code. Check
they match and tap **Adopt**. The running node sends it the Wi-Fi network and password, and the
cluster and its key if it's in one, over an encrypted radio link (ESP-NOW, the key agreed fresh for
that one node). The new node restarts onto the network and, in a cluster, joins it. Only a node
nobody has set up yet can be adopted: one that has a network, a cluster, an admin password, or
looks and cues of its own doesn't listen for adoption (add it from the Nodes list instead).
Adopting is done from a node that has an admin password, or from any node while it has none.

## 2. Join the production network (optional)

On the setup page, under **Network**: tap **Scan**, pick the network, type its password and tap
**Save and restart**. From the node's own access point it joins the network without restarting:
a green bar at the top says when it has joined and where the node now is (its
**aethernode-xxxx.local** name and its address). A few seconds later the node closes its access
point, your phone goes back to its usual Wi-Fi, and the page opens the node there by itself, at its
**.local** name, or at its address on phones that can't open .local names (some Android phones).
Open the page in your phone's browser rather than the sign-in window that pops up when you join
the access point: that window closes with the access point. If the network can't be joined in
25 seconds (a wrong password, out of range) nothing is saved: the page says why and the node stays
on its access point.

Saving other network settings with it (a new name, a fixed address, **Always start the access
point**), or saving from anywhere but the node's own access point, restarts the node instead;
browse to **http://aethernode-xxxx.local** (or the node's IP from your router) to get back to the
page.

If the network isn't there at power-up, the node keeps trying for 30 seconds and then starts its
own access point again, so you can always reach it. On the access point it looks for the Wi-Fi
again every 30 seconds (every 2 minutes while a phone is connected to it), and drops the access
point when it joins.

If the Wi-Fi goes away while the node is on it (a router restarting, say), the node waits 3
minutes before opening its access point. Meanwhile it looks for the network every 5 seconds on the
channel it was on, and joins as soon as it's there, so it's back within seconds of the network
returning. Looking on that one channel keeps the radio on the cluster's link, so a cluster carries
on running the whole time. (Every sixth look is on every channel, in case the network came back
on another one; the cluster link misses a second or two then.)

**A fixed address.** On a network with no DHCP, give the node its address under **Setup >
Network**: the address, the subnet mask and the gateway (the DNS server is optional), then **Save
and restart**. It applies to the cable on a WT32-ETH01 and to the Wi-Fi on other boards; leave all
four blank to go back to automatic. If the node can't be reached afterwards, the address was
wrong for that network: hold **BOOT** for 10 seconds to clear the network settings, or on a wired
node switch it off and on, after which its own access point stays up for 3 minutes (also when the
node has a Wi-Fi network set). Pulling the cable brings the access point back too.

Set an **admin password** under **Setup > Security** before the node goes on a network other
people use: without one, anyone who reaches it can change its settings and firmware (section 5).
You can set it from the access point or from the network the node is on.
It needs at least 8 characters. Five wrong tries from one device hold that device off for 30
seconds. The node speaks plain HTTP: the password and the API token cross the network as readable
text, so keep the nodes on a network only your crew uses.

The WT32-ETH01 build joins a wired network on its own (DHCP, or the fixed address above): plug in
Ethernet and find it at http://aethernode-xxxx.local. Once the cable has an address the node's own
access point switches off; it comes back if the cable goes. A wired node that also has a Wi-Fi
network set uses the Wi-Fi as a second way in: if that network isn't there it looks for it for
8 seconds every 2 minutes, and keeps the radio on the cluster's channel the rest of the time.

## 3. Pair lights

1. Press the **BOOT** button once (or **Start pairing** on the setup page). The blue LED blinks
   twice a second: the node is listening for 5 minutes.
2. Power on the new bulbs. Each one the node hears is paired to the site's mesh key and added as
   the next light: light 1 on DMX 1-5, light 2 on 6-10 and so on.
3. New bulbs obey straight away (no power-cycle was needed on the first one).
4. Press BOOT again to stop, or let it time out.
5. On the setup page, tap **Flash** next to each light to find it, then tap its name to say where
   it is. A bulb listed as **may not have paired** was still advertising when the node finished
   with it: Flash it to check. A bulb that goes quiet and is heard again while pairing mode is on
   is paired again.

A bulb that was paired somewhere else needs a factory reset first (usually a power-cycle
sequence: see the bulb's manual).

**Aputure lights** (Sidus Mesh Bluetooth, such as the MC Pro) pair one at a time:

1. Reset the light's Bluetooth in its own menu, or remove it from the Sidus app. It must be
   waiting to pair.
2. Keep it within a few metres of the node, closer than any other light waiting to pair (if two
   are about as strong the node won't guess, and says so: reset only the one to add, or hold it
   closer), and tap **Lights > + Aputure light**. The node finds it, pairs it to its own network
   (not the Sidus app's) and sets it up, in up to about 30 seconds.
   The bulbs pause meanwhile.
3. It's added as the next light, with 5 channels like a bulb. White goes out in CCT mode: the
   White fader is its level (equal red, green and blue count as white too). A colour goes out in
   HSI mode, with White paling it. Intensity with no colour and no white is dark, as on any RGBW
   light.

With an Aputure light selected, Live also has **Colour temp** (2000-10000 K) and **Green /
magenta** (-10 to +10). Blank means the light's own setting: the K box next to **White from**,
no tint. Looks, cues and fades keep them. From a console, pick **7 ch** in the light's DMX column:
intensity, red, green, blue, white, colour temperature (1-255 = 2000-10000 K, 0 = the light's
own) and green/magenta (128 = none). Companion: `/api/fixture/2?w=255&kelvin=3200&gm=-2`.

**The light's own effects.** Live has an **Effect** row for Aputure lights: the light's 15
built-in effects (Club lights, Paparazzi, Lightning, TV, Candle, Fire, Strobe, Explosion, Faulty
bulb, Pulsing, Welding, Cop car, Colour chase, Party lights, Fireworks) and a rate (far left is
the effect's own default). The light runs the effect itself, so it stays smooth however busy the
radio is. Intensity sets its level; Paparazzi, Lightning, Faulty bulb and Pulsing take the white's
colour temperature, and Faulty bulb, Pulsing, Strobe and Explosion the look's colour (white for a
white look). **None** stops it and the light goes back to the look. Looks and cues keep the
effect; in a fade it starts (or stops) at the start. **Explosion** bursts once and then waits:
**Fire** next to the rate fires it again, and so does a Go of a look or cue that has it.
From a console, pick **9 ch**: the 7 channels, then the effect (0-9 none, then 16 values each:
10-25 Club lights, 26-41 Paparazzi, ... 234-249 Fireworks) and its rate. Companion:
`/api/fixture/2?dim=255&fx=5&fxRate=128` (fx 0 = none), and `/api/fire/2` to fire Explosion again.

**0 and Sleep.** At 0 an Aputure light stays on, dark: coming back from off it would jump, so
it's never powered down by a fader. **Sleep** in the Effect row powers it down: it dims to 0
at its speed first, and stays there until a new look; a new level before it gets there calls the
sleep off, and one after wakes it. Companion: `/api/sleep/2`.

Next to the K box, one setting per light:

- **HSI / RGB**: how colours go to the light. HSI (hue and saturation, the default) or the
  light's native RGB, which sends red, green and blue as they are. White always goes as CCT.

**Speed** (every light, Aputure or bulb): the **Speed %/s** column on the Lights tab is the
fastest a light moves, in steps of 1%: intensity and colour together, the channel that moves most
stepping 1% at a time. A fader or fade faster than that is followed at
this speed, so a quick 0 to full glides up instead of jumping in a few big steps (the page sends
about 10 changes a second; an Aputure light takes about 15 messages a second; the bulbs share about
16 a second between them). Blank uses its type's default, set under the table (15 for both: 0 to
full in about 7 seconds); higher is quicker in bigger steps; 0 sends each level as it's set. Check
several lights (or **Bulbs** / **Aputure** to check a type) and **Set checked** to give them one
speed. It limits cue fades too: a fade quicker than the speed takes as long as the speed needs.
From dark only the intensity comes up, in the new colour; to dark only it goes down. Effects,
Identify's flash, Blackout and the masters aren't slowed: they act on the glided look at once.

**Battery.** A battery Aputure light (the MC Pro) shows its charge on its Live card and in the
Lights table: the plug when it's on cable power, the battery and the time it says it has left when
it isn't. The node that sends to the light asks it about once a minute, only when the lights are still
(nothing sent for 2 seconds, no bulbs pairing: asking takes the radio for half a second), and the
others in a cluster get it from that node. During a show that never rests the reading can get old;
after 5 minutes it's no longer shown. The light
doesn't say whether it's charging, only that it's on cable power.

**Remove** resets the light's Bluetooth, so it can pair again here or in the Sidus app. The light
shows **Resetting...** and leaves the list once it answers. One that doesn't (switched off, out of
range) shows **No answer** and **Remove anyway**, which drops it from the list as it is: reset it in
its own menu before pairing it again. The Aputure keys are kept in the node's settings and
backups: restore a backup onto a spare node and it runs the same lights. (An Aputure light ignores a sender whose message count goes backwards, so
the spare gives itself a new sender address when it starts, and so does a node that joins a
cluster. The cluster keeps a list of every address used, so none is used twice. You don't set
anything; the address is on the status page, under `aputure`. The one case the node can't see for
itself: a spare that was restored, or a node that joined, on firmware before 0.19.18 and was
updated afterwards. Type `aputure newaddr` on its USB console once.)

## 4. Run a show from the node (no console)

The control page has five tabs: **Programmer**, **Cuelists**, **Scenes**, **Fixtures** and **Setup**
(named as on an Onyx console since 0.30.0: before, Live, Cues, Looks and Lights). It fills
whatever screen it's on: phone, tablet or laptop. Tap the version at the top right for what's new.
Open pages update live: the node pushes changes over a WebSocket (port 81), so a GO pressed on
one phone shows on every other page at once. If that port is blocked, pages poll once a second.

- **Programmer** works like a console's programmer. Tap lights to select them (tap again to deselect,
  **All** / **None**), then set them with the encoders: **Intensity**, **Red**, **Green**, **Blue**
  and **White**, each with a fader, a value box, **-**/**+** buttons and the mouse wheel (fine
  steps; Shift for coarse). The **% / 0-255** toggle shows levels as percent or DMX values. **Colour picker** mode swaps the R/G/B encoders for a picker that sets
  the same values, so the two always agree. Swatches, **Full** and **Out** are shortcuts.
  - Each light's card shows what it's outputting (colour and %) and who controls it: **console**
    (Onyx or another sACN/Art-Net source), **local** (set here, or by a look or cue), **parked**,
    or **idle** (nothing is controlling it, so it holds its last look).
  - **Grand master** and **Blackout** act on everything, after the merge, parks included.
  - Levels set here go in the **programmer** and stay over any look or cue until you clear them
    (lights in it are marked **P**), so recalling a look changes only the lights the programmer
    doesn't hold. **Clear** empties the programmer and **Clear sel** just the selected lights: each
    fades (over the time beside them) back to the look or cue under it, or out if there's none.
  - **Edit** on a look (or on a cue, for its look) clears the programmer and puts the look in it,
    live. Change the lights, then **Update** stores the programmer in the look (lights you added
    join it) or **Cancel** drops the changes. A look used by several cues changes in all of them.
  - **Release All** (under the grand master) clears the programmer, scenes and cuelists, effects and parks.
    Lights go back to the console if it's sending, or hold their look.
  - **Park** locks the selected lights at their level: nothing else (console, cues, the programmer) can
    change them until you unpark. While a light is parked the encoders change its parked level.
    Park only matters when something else is also trying to control the light: on a node with no
    console running it looks no different from setting a level.
  - **Identify** flashes a light white and off, twice a second, for 5 s. It goes over a park without removing it.
- **Map** (from 0.33.0): **Tiles** / **Map** beside the Fixtures heading shows the lights as dots on a
  plan of the room, each in its live colour with its level. Tap a light to select it (tap again to
  deselect), or drag a box round several (Shift or Ctrl adds them to the selection); the encoders
  and swatches then act on them as with the tiles. **Layout** lets you drag the lights to where
  they really are (drag a selected light and the whole selection moves with it). Each place is
  saved in the settings, shared by the cluster like the groups. A light not placed yet sits in a
  grid with the others. Older firmware keeps the lights but not their places.
- **Groups:** the row above the lights. Tap a group to select its lights (Shift adds them to the
  selection). **+ Group** saves the selected lights as a group; tap a group, then **Update**,
  **Rename** or **Delete** to change it. Each group is also an API target, `g<number>` (hover a
  group to see its number), so a Companion button can set a whole group.
- **Submasters:** each group gets a fader under the lights. It scales the group's intensity after
  everything else (console, cues, parks), like a console's submaster; a light in two groups gets
  both. They start at full and aren't saved: a power cut puts them back to full (a crash or a
  restart keeps them, see below).
- **Effects:** pick an effect (**Breathe**, **Chase**, **Rainbow**, **Flicker** or **Strobe**), the
  lights to run it on (the selection, all lights or a group), its period (one cycle, in seconds),
  size and spread, and tap **Start**. Up to 8 run at once, each listed with a **Stop**. Effects
  shape whatever the lights are already doing (Rainbow sets the colour), but not parked lights or
  a light being identified. **Release All** stops them all.
- **Appearance** (Setup): accent colour and a dark, black or light background, per browser.
- **Full**, **Out** and the swatches fade over the time picked beside them (Snap to 5 s); the
  encoders always change at once.
- **Scenes** (called looks from 0.5.0 to 0.29.0): set the lights (in the Programmer, or from Onyx) and tap
  **Record**. **Go** recalls a scene with its fade (change it on the card any time); **Release**
  fades out the lights it holds and lets them go; tap its number or name to change either (cues
  and the schedule follow a new number); **Edit**
  changes it live (see above); **Re-record** replaces it with everything lit now; **At power-up** makes it the look the node starts with after a power cut. The
  dots show each light's colour in the look.
- **Cuelists:** each cue recalls a scene, with a label, fade, delay and optional follow
  (run the next cue by itself). **Record cue** stores what is lit now as a new look and adds a cue
  for it in one step; **Add cue** uses a look you already have. Big **GO** and **BACK** buttons;
  the space bar is GO while the tab is open. **RELEASE** fades out the lights the cuelist holds and
  takes it back to before cue 1. Show mode has RELEASE on every cuelist and under every scene. **Save** lights up when there are unsaved changes.
- **Cue lists:** **+ List** adds another cue list (up to 8, 100 cues in all), shown as buttons
  above GO; tap one to work on it, with its own GO and BACK. Each list keeps its own place, so a
  house-lights list and a show list can run side by side. When two lists set the same light, the
  last one to GO wins. List 1 is the one the plain `/api/cue/...` URLs and OSC `/cue/...` run.
- **Schedule** (Cues tab): timed events. Each has a time, the days it runs and what it does:
  recall a scene (with its fade or another), GO a cuelist, jump to a cue, or Release All. For
  example doors open at 18:30 on show days, house lights off at 23:00 every night. The node sets
  its clock over the internet (NTP); set the time zone under **Setup > Network > Clock** (a list of
  common ones, or any POSIX TZ string). With no internet, the panel says the clock isn't set and
  offers **Use this device's time**: it sets the node's clock from the phone or laptop the page is
  on, until the next restart. In a cluster the time zone is the cluster's, and a member with no
  clock takes it from one that has it, so the schedule runs at the same times whichever node
  leads. An event the node missed by up to 90 minutes (a restart, the clocks going forward in
  spring) runs as soon as it can, once; when the clocks go back in autumn the repeated hour runs
  nothing again (0.25.0). Events are saved with the looks and cues, and in backups.
- **Find lights** (Lights tab): flashes each light in turn and asks for its name, so you can walk
  the rig and label everything. Cancel stops.

**Who wins.** Every source has a priority, sACN-style, and the highest wins each light: Identify
(1100), Park (1000), the console (its sACN priority, usually 100; Art-Net counts as 100) and
local control (Live, looks, cues: 50 by default). So out of the box the node is a backup: as
soon as Onyx sends, Onyx is in control, and when it stops, control comes back to local, with a
1 s crossfade. To make the node override the console instead, raise **Setup > Network > Sources > Local
control priority** above the console's. The Sources table shows everything sending right now.

**White.** The bulbs are in colour mode or white mode, never both: a command carrying colour and
white-LED levels together is dropped. So each light's **White from** setting (Lights tab) says:

- **Auto** (the default): White alone uses the bulb's white LEDs, a clean neutral white. With a
  colour set too, White is added to the colour through the RGB LEDs and the mix scaled to fit:
  red with full white is pink, and moving either one changes it. A fade from a colour
  to white goes through pastels, then switches to the white LEDs at the end.
- **RGB only**: white is always mixed from red, green and blue (it looks slightly purple on C-2).
  For a bulb without white LEDs: the **LED test** shows it (step 6 stays dark or blue).

**RGB white** (Lights > Bulb tools). On Auto, the bulb has to switch from its white LEDs to its RGB
LEDs when a colour joins white, and the two whites don't look alike, so the light jumps. Set the
light's RGB white (the red, green and blue that make its white) to look like the white LEDs and the
jump goes: **Match white** flips the light between the two every 1.5 s for a minute while you
adjust it.

**Command tester** (Lights > Bulb tools). The bulbs don't have DMX channels: each command is a
mode (colour or white) plus a few bytes. The tester sends exactly the bytes you type and holds the
light for a minute so nothing else overwrites them; **Release** gives it back. Use it to find out
what a bulb's warm and cold bytes do, or whether some other combination mixes colour and white.

**Speed.** Each command is broadcast for the **send time** (Setup > Output, 50 ms by default),
so the node sends about 16 commands a second, shared by every light that's changing. Shorter is
faster but bulbs may miss commands. A bulb misses the odd one anyway, so once a light stops
changing its last value goes out three more times (after 0.12 s, 1 s and 4 s), each with a new
sequence number, using air time nothing else needs: a missed Out or end of a fade corrects itself. **Lights > Bulb tests > Blink test** blinks a light at a set
rate to find where it stops keeping up.

Looks and cues are stored on the board and survive a restart.

## 5. Firmware, backup and reset (Setup tab)

- **Firmware:** choose a `firmware.bin` and tap **Update**. The node restarts into it on trial:
  the new firmware is kept once it has run for a minute and is on the network (or has its own
  access point open). If it restarts three times without getting there (a crash, or five minutes
  off the network each time), the node goes back to the previous firmware by itself. Lights hold
  their look while it restarts.
- **Updates:** **Check for updates** asks the update feed for the newest firmware and shows its
  version and notes; **Install** has your phone or computer download it, check its size and
  sha256 against the feed and send it to the node, which restarts into it on the same trial as an
  upload. So the device you're using needs internet access, not the node. Tick **Look for updates
  when this page opens** and the page looks each time you open it (and every 6 hours while it
  stays open) and shows "v… is out" at the top; it never installs on its own. The feed address
  (**Update feed**, an `https://` address; empty = never look) is shared by a cluster. Before
  0.26.0 the node downloaded updates itself and looked at night.
- **Backup:** type a backup password (6+ characters) and tap **Download backup**. The file holds
  the settings, lights, looks and cues; the mesh key and passwords inside are encrypted with that
  password. Keep a backup of every node, and the password.
- **Restore:** choose a backup file, type its password, tap **Restore**. It replaces everything on
  the node and restarts it: a spare node takes over without re-pairing any bulb.
- **Factory reset** erases everything, mesh key included, after you type RESET. Bulbs paired to
  that key would need resetting and pairing again, so download a backup first.
- A **watchdog** restarts the node by itself if its main loop stops for 20 seconds. The status
  then shows why it restarted ("Stuck").
- **After a crash, a watchdog or a restart** (not a power cut, a factory reset or a restored
  backup), a node on its own carries on with the show it had: each light's look, where every cue
  list was (a fade goes on from where it was), the grand master, blackout, submasters, effects,
  parks and the lights put to sleep. The power-up look is for a power cut. A cluster has its own
  way: the next leader carries on (0.25.0).
- **If the node can't read what it stored.** The status on the Setup tab shows a red **Storage** line. Settings
  that this firmware can't read (after going back to older firmware, say) are kept, not replaced:
  the node runs on defaults with its own access point until you install the firmware that wrote
  them, restore a backup, or save new settings (the unreadable ones are then kept aside). A show
  that can't be read is treated the same way: it stays where it is and the node starts with an
  empty show, until you install the firmware that wrote it or start a new show (record a look,
  restore a backup). In a cluster the node takes the cluster's show instead of sending its empty
  one out. Either way the unreadable show is then moved aside as `/show.bad`. The same line
  says so if settings or the show can't be saved (storage full or failing): the node tries again
  after 30 seconds, then every 5 minutes.
- **Names** of looks, cues, cue lists and schedule events hold up to 32 bytes: a longer one is cut
  short (accented letters and symbols take 2 to 4 bytes each).

**Who can do what.** With an admin password set, anyone who reaches the node can run the show:
lights, scenes, cues, masters, effects and Locate. Everything else asks for the password, once per
browser: the page has its own login box, and **Log out** under **Setup > Security** forgets it.
Turn on **Lock the page** there to ask for it before anything at all, the show included; while
it's on, Companion needs the **API token**. The token runs the show: lights, looks, cues, masters, effects and
Locate. That includes recording a look, updating or deleting one and choosing the power-up look,
so the token can change the stored looks. Everything else needs the **admin password** once one
is set: settings, replacing the whole show file,
pairing, the light tests, restart, and above all firmware, backup and restore, factory reset, the
cluster and the token itself. In a cluster the admin password, the lock and the token are the cluster's:
set either on one member and every member has it, and a node that joins takes them. Remove the
password on one member and it's removed on all; a member that simply never had one doesn't take
the others' away (and if a node that has a password joins a cluster that never had one, the
cluster takes that node's).

**A node with no admin password** (every new node) takes everything from anyone who reaches it:
the show, settings, firmware, backups and its first password. The page shows **No admin password**
until you set one, under **Setup > Security**, from wherever you are. (Before 0.31.0 the first
password and firmware were only taken over the node's own access point.) A node that joins a
cluster or is adopted takes the cluster's password.

A change sent from another node's page (Update all, Add to cluster, Locate) is only taken when it
was sent the way those pages send it, which a form on someone else's page can't do. Because of
that, a node's page from before 0.19.23 can't send firmware to a node on 0.19.23 or later: update
from the newer node's page.

Requests that control or change the node are refused from a web page on another site, whatever
the login (a page you happen to have open can't drive the node through your browser). Companion,
scripts and the node's own pages are unaffected. Reading is not covered by this: the status, the
settings without their secrets, the show and the live status on port 81 can be read by anything
on the network, password or not.

**More than one node.** Setup > **Nodes** lists every AetherNode on the network with its address,
firmware, Wi-Fi signal (above -60 dBm is good, below -72 weak), uptime and lights; **Open** goes to
its page, and **Locate** turns its blue LED on solid for 2 minutes so you can find it. To update them all, choose the firmware file and tap **Update all nodes**: they go one
at a time, each restarting and passing its health check (a minute, on the network) before the next, with the node
you're on last. A node built for another board (WT32-ETH01 against the USB DevKit) is skipped, and
the run stops at the first node that fails. If the nodes have an admin password it asks for it.
With no file to hand, **Bring every node up to this one's version** (0.32.0) does the same from the
node you're on: every node on the list with older firmware for the same board fetches this node's
own firmware from it over the network, one at a time, each passing its health check before the
next, and a cluster's leader last. It says first which nodes it will update and which it leaves
(another board, up to date, newer). A node on 0.31.0 or older can't fetch yet: the page sends it the
firmware instead, so the first round may take a little longer. With an admin password set it uses
your login on this page (every node in the cluster takes it), and asks for the password of a node
that has a different one.

**How much a node holds.** The status list's **Room** line shows how full the settings and the
show are (each can be up to 32 KB of text, and less on a node short of memory). When one is nearly
full the line turns amber, then red, and a change that would go past it is refused with a message
before anything is changed: delete looks, cues or schedule events you don't use, or remove lights
you no longer need. Pairing mode won't start, and won't add a light, without room for it.
In a cluster, the leader's **Setup > System > Updates** offers **Install on every member** once a
newer firmware is out: each member downloads it from the feed itself (the right one for its
board), one at a time with the same health check, and the leader goes last.

**Clusters.** Nodes in a cluster share their lights, groups, looks, cue lists, schedule and output
settings, so a change on any one of them reaches the others within a few seconds (the newest
change wins), and any member's page controls every light. Each keeps its own name, network,
passwords, inputs (universe, sACN/Art-Net/OSC), sources and clock, so a change there can't cut
another node off. Every member must still be on the same Wi-Fi network: to move the cluster to
another one, pick it (and its password) in **Setup > Network** on any member and tap **Use on every
member**. Each node restarts onto it, this one last; one that can't join it within 90 s goes back
to its old network by itself.

1. On one node, **Setup > Nodes > Cluster**: type a name and tap **Create**. Its lights and show
   become the cluster's.
2. In its Nodes list, tap **Add to cluster** next to each other node. That node's own lights and
   show are replaced by the cluster's (it asks first, and for that node's admin password if it has
   one).
3. The Cluster panel lists the members, the leader and whether they're all in step. The node
   that leads keeps the lead for as long as it's running: one that joins or restarts follows it.
   When the leader goes away, the member with the lowest priority number takes over (with equal
   numbers, one that has been running goes before one that has just started, then the lowest ID),
   about 6 seconds later. A leader that crashes and comes straight back follows whoever took
   over, so the look and the cue positions carry on. A member that loses the others for a while
   (out of range, say) leads itself meanwhile so its lights keep running, and follows the
   cluster's leader again when it hears it. A member whose priority number is lower than
   the leader's takes the lead from it. **Leave cluster** keeps the node's current lights and show
   but stops sharing.

**What the top of the page tells you.** These show on every tab, on every member's page:

- **Saved on all 3 nodes** appears for a few seconds after you save something (a look, a cue list,
  a setting) once every member holds it. While it's on its way you see **Sending to the other
  nodes**. The settings and the show travel over the cluster link (ESP-NOW), not the Wi-Fi.
- **aethernode-xxxx out of step** stays up for as long as a member doesn't hold the newest
  settings and show. Tap it, or the network chip beside it, for the list: each member, whether
  it's in step, its own network link and when it was last heard, plus how control from this page
  travels (it runs here on the leader; from a member it goes to the leader over the cluster link).
- **Firmware differs** means a member runs another firmware version than this node. A fix only
  helps once every node has it, and nodes on different versions may not share everything: tap it
  to go to **Setup > System** and update them all.
- **v0.x is out** means a newer firmware has been published. It needs **Check once a day** ticked
  under **Setup > System > Updates** (off by default, shared by the cluster); the leader checks
  and every member's page shows it.
- A red bar, **Connection to the node lost**, with the page greyed out, means the node has stopped
  answering this page (power, Wi-Fi, a restart): what's on screen may be out of date. The page
  keeps retrying and comes back by itself.

**Several people editing.** Each page keeps a copy of the show and loads it again when it changes
anywhere (another page, Companion, another member). A save made from an out-of-date copy is
refused, not applied: the page loads the newest show and asks you to make the change again. If
you have unsaved cue or schedule changes and someone else changes the cue lists meanwhile, the
**Unsaved** mark says so and **Save** asks whether to load theirs or save yours over it. Recording
a look from a member's page never replaces a look recorded elsewhere in the same moment: it takes
the next free number.

The members talk to each other directly over the Wi-Fi radio (ESP-NOW, encrypted with the
cluster's key) and, since 0.36.0, over the network as well (UDP port 5570, sealed the same way).
Over the network, members on any access point of the same network form one cluster, whatever
channel each one's access point is on: on a campus with many access points, join every node to
the same network name and they find each other. They find each other by broadcast; if the network
doesn't pass broadcasts between its access points, list the other nodes' addresses in each node's
`clusterPeers` setting (docs/api.md). By radio alone (no network, or before 0.36.0), every
member's Wi-Fi must be on the same channel (on a mesh Wi-Fi system, fix the 2.4 GHz channel). A node on its own access point puts it on the
cluster's channel. If the network changes channel, the members on it move with it and remember the
new one; a wired member, which has no Wi-Fi of its own to follow, notices that it hears nobody
(after 10 seconds), listens on each channel in turn and moves its link to where the others are,
within about half a minute.

**With no router at all.** A cluster member that can't find its Wi-Fi network opens the cluster's
own access point, **AetherNode <cluster name>**, on the cluster's channel, and every member opens
the same one, so a phone stays connected whichever node it's near. Its password is the same on
every member: the Cluster panel (**Setup > Nodes**) shows it (**Show its password**), and so does
the USB console at every start. It's made from the cluster's key until you **choose your own**
there (8-63 characters; it needs the admin password): write it on the nodes' labels, because
without it you can only get onto a node with the USB console or by clearing its network settings
(hold **BOOT** for 10 seconds, which also takes it out of the cluster). The cluster link carries on over ESP-NOW either way, so the show keeps running. When
the Wi-Fi comes back, each member joins it again.

**The network panel.** The first chip in the top bar shows how this node is connected (Wi-Fi,
Ethernet, own access point) and, in a cluster, how many nodes are on the link. It turns red when a
node had a problem in the last 10 minutes. Tap it for every link: this node's Wi-Fi and signal,
its access point and who's on it, the cluster link, and each member's network, signal, memory and
last restart. **Lately** lists what happened and the likely cause:

- a member that went quiet: still on the Wi-Fi (its radio isn't reaching this node), offline on
  both (lost power, crashed or out of range), or it had no Wi-Fi already;
- a member that came back: whether it restarted, and why (power on, power dip, crash, stuck, or
  network stuck: on the Wi-Fi or the cable but unable to send for a minute), or didn't restart and was just out
  of reach;
- a member or this node losing or joining the Wi-Fi, and a crash (the report is on that node's
  page).

Members send their health in the cluster link's hello, so it works with no Wi-Fi.

**The leader runs the show.** It works out every light's level (looks, cues, the programmer,
effects, masters and any console) and tells the other members, so the whole cluster shows one look.
Each light is sent by one node: the leader, or the node picked under **Lights > Sent by** (pick one
near the light). A light paired on a node in a cluster is sent by that node from the start: it was in
reach. If that node goes quiet for 3 s, the leader sends to the light instead, and it goes on doing so
when the node comes back until that node has settled in again (a few seconds), so the light is never
left without a sender.

On any member, the page, Companion and OSC control the whole show. What you do there goes to the
leader over the cluster's own link, not the Wi-Fi network, and is sent again until the leader
confirms it, so it keeps working with no router at all. The header shows **Leader** on the leader
and **Show on <name>** on the others. sACN or Art-Net that reaches a member is passed on to the
leader too.

If the leader goes (power, range), the next one carries on from the look it had a moment before:
a fade carries on with the time it had left, a cue waiting for its delay or a follow comes on time,
and the effects, submasters and parked lights are as they were. (Before 0.23.0 the look stopped
mid-fade, effects stopped and every submaster went to full.) The programmer is not carried over:
its lights hold their level. The schedule runs on the leader only.

Every member must run the same firmware version. A node that hears a member on firmware with
another cluster format shows **Needs the same firmware**; the one with the newer firmware neither
leads nor sends to its lights until the others are updated, so two halves of a cluster never drive
the lights at once. Update every node (Setup, System, Update all).

## 6. Companion

Every route, its parameters, who may call it, the OSC addresses and the limits (64 looks, 100
cues, 8 cue lists, 32 schedule events, 3 live pages) are in [`api.md`](api.md). The common ones:

Use Companion's **Generic HTTP** module and send **POST** requests to the node:

| Button | URL |
| --- | --- |
| GO / BACK | `http://aethernode-xxxx.local/api/cue/go`, `.../api/cue/back` |
| Jump to cue 3 | `.../api/cue/3/go` |
| GO / BACK on cue list 2 | `.../api/list/2/go`, `.../api/list/2/back`, cue 3 of it: `.../api/list/2/cue/3/go` |
| Look 2 with a 3 s fade | `.../api/look/2/go?fade=3` (leave out `fade` for the look's own; `/api/scene/2/go` still works) |
| Light 1 to half, red | `.../api/fixture/1?dim=128&r=255&g=0&b=0&fade=1` (`1,2,5` for several, `g2` for group 2, mixes like `1,g2`, `all` for every light) |
| Master to 80% | `.../api/master?value=0.8` |
| Group 1 submaster to half | `.../api/group/1/master?value=0.5` |
| Chase on group 2 | `.../api/effect?type=chase&target=g2&period=2&size=0.5&spread=1` (types: `breathe`, `chase`, `rainbow`, `flicker`, `strobe`) |
| Stop effects | `.../api/effect/all/stop` (or the id the start returned; a cluster member returns none, so read it from the status) |
| Blackout on / off | `.../api/blackout?on=1`, `...?on=0` |
| Park / unpark light 4 | `.../api/park/4?dim=255&w=255`, `.../api/unpark/4` (groups and lists work here too) |
| Clear the programmer | `.../api/programmer/clear?fade=1` (`&lights=1,2,g3` for some) |
| Edit look 3 / update / cancel | `.../api/scene/3/edit`, `.../api/programmer/update`, `.../api/programmer/cancel` |
| Release scene 2 / cuelist 1 | `.../api/scene/2/release`, `.../api/cue/release` (`.../api/list/2/release` for list 2) |
| Release All | `.../api/release` |
| Identify light 4 | `.../api/identify/4` (`?ms=10000` for longer; `.../api/identify?stop=1` stops) |

Each scene's number is shown beside its name in the Scenes tab. Once an admin
password is set, add `&token=...` (or `?token=...`) with the API token from **Setup > Security**,
or better, where the sender lets you set headers, send `Authorization: Bearer <token>` instead (a
token in a URL ends up in logs).

### OSC

The node also listens for OSC on UDP port 8000 (**Setup > Network > Input** turns it off or changes the
port). Companion's **Generic OSC** module, TouchOSC, QLab and most consoles can send it.

| Address | Does |
| --- | --- |
| `/cue/go`, `/cue/back` | GO, BACK |
| `/cue/3/go` (or `/cue/go 3`) | jump to cue 3 |
| `/list/2/go`, `/list/2/back`, `/list/2/cue/3/go` | the same on cue list 2 (`/cue/...` is list 1) |
| `/look/2/go [fade s]` | recall scene 2 |
| `/look/2/release [fade s]`, `/cue/release`, `/list/2/release` | release scene 2, cuelist 1, cuelist 2 |
| `/master <level>` | grand master |
| `/group/1/master <level>` | group 1 submaster |
| `/blackout 1`, `/blackout 0` | blackout on, off |
| `/release` | clear local levels and effects |
| `/effect/stop` | stop every effect |
| `/light/<target>/dim\|red\|green\|blue\|white <level> [fade s]` | set one channel |
| `/light/<target>/rgb <r> <g> <b> [fade s]` | set the colour |

`<target>` is the same as in the URLs: `4`, `1,2,5`, `g2` or `all`. A level is a float 0-1 or an
integer 0-255: the integer 1 is 1 out of 255, not full, so send floats when in doubt. An `/aether` prefix (`/aether/cue/go`) also works. OSC has no password, so on a
network you don't trust, turn it off.

## 7. Onyx

- Output **sACN** to the node's IP (unicast), on the node's universe (1 unless you changed it
  under **Input**). Art-Net also works: Onyx's Art-Net universe 0 is the node's universe 1.
- Each light is a 5-channel fixture: **Dimmer, Red, Green, Blue, White**, starting at the address
  shown on the setup page.
- When Onyx stops sending, the lights hold their last look.

## BOOT button

| Do this | What happens |
| --- | --- |
| Press | Pairing mode on or off |
| Hold 3 s, then let go (LED stays on after 3 s) | Start the node's own access point now. It stays up until the node is restarted; the node stays on the Wi-Fi too, or goes on looking for it |
| Hold 10 s (LED flickers fast) | Reset the network settings and passwords, then restart. The node leaves its cluster and makes a new API token (update Companion). Lights and the mesh key are kept |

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
| On solid, no flicker | **Locate**: someone tapped Locate for this node |

To find a node, tap **Locate** next to it in **Setup > Nodes** (any node's page works). Its blue LED
stays on solid for 2 minutes; tap **Stop locating**, or the **Locating** chip in the top bar of its
own page, to end it sooner. The WT32-ETH01 has no status LED, so Locate does nothing there.

## USB console

Still there for testing (115200 baud). New commands: `net` (mode and IP), `config` (settings,
secrets left out), `wifi <name> <password>` (join a network; no spaces in the name),
`pairmode on/off`, `go <scene>`, `cue go`, `cue back`, `release` (Clear all) and
`aputure newaddr` (moves the node to a new Aputure sender address, to test that the lights follow).
