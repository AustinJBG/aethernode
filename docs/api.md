# AetherNode network API

A reference for scripting a node with curl, Companion, QLab or anything else that can send HTTP or
OSC. It describes firmware **0.20.0 InDev** and was written from the code (`firmware/src/web.cpp`,
`firmware/web/ota.js`, and `access`, `web_guard`, `osc`, `playback`, `config` under
`firmware/lib/aether_core/src/aether/`). Where something could not be told from the code it says
"not checked".

Contents: [Basics](#basics) · [Who may call what](#who-may-call-what) ·
[Sending values](#sending-values) · [Answers and errors](#answers-and-errors) ·
[Clusters](#clusters-what-a-member-passes-to-the-leader) · [Routes](#routes) ·
[WebSocket](#websocket-live-status-port-81) · [OSC](#osc) · [Limits](#limits) ·
[Examples](#worked-examples)

## Basics

- **Base URL:** `http://<node-ip>/` or `http://<name>.local/` (the node's name setting, announced
  over mDNS; out of the box `aethernode-xxxx`). Plain HTTP on port 80. There is no HTTPS.
- **Methods:** only `GET`, `POST` and `OPTIONS` are registered. Every change is a `POST`.
- **Looks and scenes are the same thing.** The page says "look"; the show file and most paths say
  "scene". Only `/go` and `/record` have a `/api/look/...` spelling; the rest are `/api/scene/...`.
- **Ports a node listens on:**

  | Port | What |
  | --- | --- |
  | TCP 80 | The control page and this API |
  | TCP 81 | WebSocket: live status, node to client only |
  | UDP 8000 (the `oscPort` setting) | OSC, when the `osc` setting is on |
  | UDP 5568, UDP 6454 | sACN and Art-Net input (not covered here) |
  | UDP 40211 | The node list's heartbeat between nodes (not covered here) |

## Who may call what

Every route has one of four levels. They are decided in `access.h` (`decide`) and applied in
`web.cpp` (`allow`).

| Level | Routes | Admin password set | No admin password (a new node) |
| --- | --- | --- | --- |
| **Open** | Most `GET`s: status, settings, show, node list | Anyone | Anyone |
| **Control** | Running the show: lights, looks, cues, masters, effects, Locate | Anyone; with **Lock the page** on, the API token or admin login | Anyone |
| **Admin** | Changing the node: settings, the whole show file, pairing, tests, restart | Admin login | Anyone |
| **Risky** | Firmware, backup, restore, factory reset, cluster membership, the token | Admin login | Anyone |

(Before 0.31.0 a node with no password took Risky requests only over its own access point, so its
first password couldn't be set from the network it was on; and Control needed the token or the
login whenever a password was set.)

Things to know:

- **Open reads stay open when a password is set.** `GET /api/status`, `/api/config`, `/api/show`,
  `/api/nodes`, `/api/adopt`, `/api/wifi/scan`, `/api/events`, `/api/sidus` and the WebSocket need no
  login. `/api/config` leaves the secrets out (it only says whether each is set).
- **Admin login:** HTTP Basic auth, user `admin`, the admin password
  (`curl -u admin:<admin-password> ...`), or the session `POST /api/login` answers, as
  `Authorization: Bearer <session>`. A request that needs it and has none gets `401` with a JSON
  error, and since 0.31.0 no `WWW-Authenticate` (the page asks for the password itself; the
  browser's own pop-up came up for every light touched).
- **`POST /api/login`** `{"password":"..."}` (0.31.0) answers `{"ok":true,"session":"<32 hex>"}`.
  The session is made from the admin password and the cluster key: it works on every member of
  the cluster and stops working when the password changes. A wrong password is `401` and counts
  as a wrong login; a node with no password answers `409`. The page keeps the session in the
  browser until **Log out**.
- **Lock the page** (`lockPage` in `/api/config`, the cluster's): with a password set, Control
  routes need the token or the login too, and the status says `"locked":true` so the page opens on
  its login. Open reads stay open.
- **API token:** either `Authorization: Bearer <api-token>`, or `token=<api-token>` in the query
  string or a form body. Use the header where the sender allows it: a token in a URL ends up in
  logs and browser history. A `token` key inside a JSON body is not read. The token only opens
  Control routes. The node makes a token at first boot; `GET /api/token` shows it and
  `POST /api/token/new` replaces it (both Risky). It is only needed while the page is locked.
- **The token can change looks.** Recording a look, updating or deleting one and setting the
  power-up look are Control routes, so the token is enough for them. Only `POST /api/show` (the
  whole show file) needs the admin login.
- **A node with no admin password** takes everything from anyone who reaches it, its first
  password included, so set one before the node goes on a network other people use. The page
  shows **No admin password** until then.
- **Wrong logins.** An address that gets the admin password or the token wrong 5 times, each within
  30 s of the last, gets `429` on everything that needs a login for 30 s, without it being
  checked. A login that works clears its count. A new admin password needs at least 8 characters
  (`400`); one set before 0.22.2 keeps working.
- **Plain HTTP.** The node has no HTTPS: the admin password and the token cross the network as
  readable text, so anyone who can capture traffic on that network can read them. Keep the nodes
  on a network only your crew uses.
- **OSC has no login at all.** See [OSC](#osc).

### Requests from web pages (the `Origin` header)

Only matters if the request comes from a browser page. Checked on every Control, Admin and Risky
route (`access.h`, `originAllowed`); open `GET`s are not checked.

- No `Origin` header (curl, Companion, scripts): allowed.
- `Origin` is the node itself (same host as the `Host` header): allowed if that host is an IPv4
  address, a name with no dot, or a name ending `.local`, `.lan`, `.home`, `.home.arpa`,
  `.internal` or `.localdomain`.
- `Origin` is another node's page (`http://` plus a private IPv4 address, or `http://<name>.local`):
  allowed only on the cross-node routes (marked **x-node** in the tables), and only if the request
  is a `GET`, or has `Content-Type: application/json`, or carries an `X-AetherNode` header (any
  value; the page sends `1`). A firmware upload from another node's page is a form, so it needs
  the `X-AetherNode` header.
- Anything else: `403`, `{"error":"refused: this request came from a page on another site"}`.

Cross-node routes also answer with CORS headers (`Access-Control-Allow-Origin` and so on) when the
`Origin` is a private address or a `.local` name. So do `GET /api/status` and `GET /api/nodes`.

### The name a request uses (the `Host` header)

A request for `/api/...` must reach the node by an IPv4 address, a name with no dot, or a name
ending in one of the local endings above (`.local`, `.lan` and so on). One whose `Host` is any
other name gets `421`, `{"error":"refused: reach the node by its address or a local name"}`. A site
on the internet can point its own name at a node's address once its page has loaded ("DNS
rebinding"); the browser then counts the node as that site, and its page could read the node's
answers, the open reads included. A request with no `Host` (HTTP/1.0) is let through, and so is any
path outside `/api/` (a phone's captive-portal check on the access point names a public site). The
page is sent with `X-Frame-Options: DENY` and `Content-Security-Policy: frame-ancestors 'none'`, so
no other site can show it in a frame (0.22.2).

## Sending values

Parameters can go three ways, and handlers read them in this order (`Params` in `web.cpp`):

1. the query string: `POST /api/fixture/1?dim=128&fade=2`
2. a form body (`Content-Type: application/x-www-form-urlencoded`, what `curl -d` sends by default)
3. a JSON body: `{"dim":128,"fade":2}`

A query or form value wins over the same key in JSON. `true`, `on` and `yes` count as 1, and
`false`, `off` and `no` as 0, in a query, a form or JSON (since 0.21.0: before it `?on=true` read
as 0). A number given that isn't one (`abc`, `nan`) counts as not given, except where the table
says it's refused. The grand master, the group masters and blackout refuse a body that isn't valid
JSON with `400`.

**A JSON body must not be sent as a form.** If the content type is
`application/x-www-form-urlencoded` the body is split into form fields and the JSON is never seen.
With curl, add `-H "Content-Type: application/json"` whenever the body is JSON.

A few values are only read from the query string or a form, never from JSON: `token`, `base`
(`POST /api/show`), `level` (`GET /api/auth`) and `cmd`
(`POST /api/sidus`). `POST /api/config`, `/api/show` and `/api/restore` take a JSON body only.

**Targets.** Where a path has `{target}`: a light ID (`4`), a list (`1,2,5`), a group (`g2`), a
mix (`1,g2`) or `all`. A part that names no light or group fails the whole request with `404`
(`no such light`, `no such group`).

**Light values** (`/api/fixture`, `/api/park`). All optional; a channel left out keeps its value.

| Name | Range | Meaning |
| --- | --- | --- |
| `dim`, `r`, `g`, `b`, `w` | 0-255 (clamped) | Intensity, red, green, blue, white |
| `ct` | 0-255 | White's colour temperature: 0 = the light's own, 1-255 = 2000-10000 K |
| `kelvin` | 2000-10000 (clamped), 0 = the light's own | The same, in kelvin. Wins over `ct` |
| `gm` | -10 to 10 | Green/magenta tint (0 = none) |
| `fx` | 0-15 | The light's built-in effect (Aputure), 0 = none. 1 Club lights, 2 Paparazzi, 3 Lightning, 4 TV, 5 Candle, 6 Fire, 7 Strobe, 8 Explosion, 9 Faulty bulb, 10 Pulsing, 11 Welding, 12 Cop car, 13 Colour chase, 14 Party lights, 15 Fireworks |
| `fxRate` | 0-255 | The effect's rate, 0 = its default |
| `fade` | 0-600 seconds | Above 600 is taken as 600; negative is the same as leaving it out |

## Answers and errors

Answers are JSON. Success is `{"ok":true}`, with `"restart":true` when the node is about to
restart, and sometimes more (`id`, `showVersion`, `via`, `seq`). On a cluster member a command
passed on to the leader answers `202` (see [Clusters](#clusters-what-a-member-passes-to-the-leader)). An error is `{"error":"<text>"}` with one
of these codes:

| Code | When |
| --- | --- |
| `400` | A value is missing or out of range; the text says which. Also a request the node can't read: no request line, a `Content-Length` that isn't a number, or `Content-Length`, `Content-Type` or `Transfer-Encoding` given twice |
| `401` | Needs the admin login (or, on a locked node's Control routes, the token). JSON, with no `WWW-Authenticate` since 0.31.0 |
| `403` | Came from a page on another site (see above) |
| `404` | No such light, group, look, cue, cue list or effect. An unknown path answers `404` as plain text `not found` (in access-point mode an unknown `GET` is redirected to the page instead) |
| `409` | Can't be done in the present state: no next cue, the show is full, 8 effects running, already in a cluster, no mesh key yet, an update already running. On `POST /api/show`, the show changed since it was loaded (see that route) |
| `413` | The request is too large. Head plus body over 4096 bytes is only read on `/api/show`, `/api/config` and `/api/restore`, up to each one's limit. On a cluster member: the command is too long to pass to the leader |
| `415` | A form upload (`multipart/...`) sent anywhere but `/api/update`, or anything that isn't a form upload sent to `/api/update` |
| `421` | Reached the node by a name that isn't local (see [the `Host` header](#the-name-a-request-uses-the-host-header)) |
| `423` | Not sent since 0.31.0 (before: a Risky action on a node with no admin password, not over its own access point) |
| `429` | Too many wrong logins from this address: wait 30 seconds (see [Who may call what](#who-may-call-what)) |
| `431` | The request's header didn't end within 4096 bytes |
| `503` | Not enough free memory just now (try again), or a cluster member that is still joining or has no leader |
| `507` | Restore: read correctly but couldn't be saved to storage |

How large requests are handled (`web_guard.h`), which explains some surprises:

- A request must arrive whole within **2 seconds** of its first bytes. One that doesn't is closed
  with no answer.
- A large body (over 4096 bytes with its header) or a firmware upload is judged from its header
  alone, before any of it is read. If the login is missing or wrong the node answers `401` or `403`
  and closes without reading the rest, so a client may report a reset connection instead
  of the status. For these requests the admin login must be in the request itself, as Basic auth
  (`curl -u` does this) or the session, and the header has to fit in the first network packet
  (1436 bytes).
- Chunked request bodies and `Expect: 100-continue`: not checked. Send a `Content-Length`.

## Clusters: what a member passes to the leader

In a cluster the leader runs the show. A member (any node that isn't the leader) does not run the
30 Control routes marked **Yes** in the "To leader" column itself. It checks the request against
its own login, sends the command to the leader over the cluster link, and answers at once with
`202 Accepted` and the command's sequence number:

```json
{"ok":true,"via":"leader","seq":41}
```

- `202` means passed on, not done. What the leader answered shows a moment later in the status
  (`GET /api/status` or the WebSocket) under `cluster.results`, the last 16 commands passed on
  from this member: `{"seq":41,"code":200}`, the leader's own code (`404` no such look, `409`
  refused, and so on), or `code` `0` when the leader never answered (it ran out of tries: the
  command may not have run). A forwarded `record` or `effect` returns no `id`: read it from the
  show. (Before 0.23.0 a member answered `200` and the leader's result was dropped.)
- Commands from one member reach the leader in the order they were sent: the next one waits until
  the leader has answered the one before (or it is given up, after about half a second).
- The command (path, query string and body together) must fit in **226 bytes**, or the member
  answers `413` `too long to pass on to the cluster's leader`.
- `503` `joining the cluster: try again in a moment` while the member is still starting, and `503`
  `the cluster has no leader to pass this to` if there is none.
- The leader runs a forwarded command only if it is a Control route.
- Everything else runs on the node it is sent to: `/api/locate` (that node's own LED), the tests,
  pairing, settings, `/api/show`, firmware, backup. Shared settings and the show then reach the
  other members by the cluster's own sync.
- OSC received by a member is passed to the leader the same way (see [OSC](#osc)).

## Routes

Columns: **Who** is the level above. **To leader** says whether a cluster member passes it on.
**x-node** marks a cross-node route.

### Status and reads

| Method | Path | Parameters | Who | To leader |
| --- | --- | --- | --- | --- |
| GET | `/` | | Open | No |
| GET | `/api/status` | | Open | No |
| GET | `/api/config` | | Open | No |
| GET | `/api/show` | | Open | No |
| GET | `/api/nodes` | | Open | No |
| GET | `/api/changelog` | | Open | No |
| GET | `/api/events` | | Open | No |
| GET | `/api/auth` | `level=admin` (optional) | Risky, or Admin with `level=admin`; x-node | No |

- `/` is the control page (gzip), with an `ETag` and `Cache-Control: no-cache`: a reload of the
  same firmware's page is answered `304` with no body (0.26.0).
- `/api/events` is what happened to the nodes lately: `events[]` (`agoS`, `at?`, `level`, `text`),
  `count` (the same number as the status's `eventCount`) and `lastCrash?` (the saved crash report:
  what the node was doing when it last crashed or froze). Before 0.26.0 the list was in every
  status as `events[]`, and the report as `lastCrash`.
- `/api/config` is the settings without secrets: `wifiPassSet`, `adminPassSet`, `meshKeySet` and
  `sidusKeysSet` say whether each exists. `503` if memory is short.
- `/api/show` is the show file (format under [Show and looks](#show-and-looks)). Its
  `X-Show-Version` response header is the show's revision, to send back as `?base=` when saving.
- `/api/nodes` is `{"self":{...},"nodes":[...]}`: this node and the others heard on the network,
  each with `id`, `name`, `ip`, `fw`, `board`, `mode`, `rssi`, `uptimeS`, `lights`, and `ageS` for
  the others.
- `/api/auth` answers `200 {"ok":true}` if this request's login would be accepted for a Risky
  action (or an Admin one with `level=admin`), else `401` or `403`. Use it to test a login
  before sending something large.

**`GET /api/status`** returns one JSON object. The same text is pushed over the WebSocket. Keys
marked `?` are only present when they apply.

| Key | Content |
| --- | --- |
| `name`, `builtIn`, `firmware` | The node's name, its fixed built-in name (`aethernode-xxxx`), and the version label, for example `0.20.0 InDev` |
| `mode`, `ip`, `ssid`, `rssi`, `apSsid?`, `apClients?` | How it is connected |
| `uptimeS`, `heap`, `heapMin`, `heapBlock`, `memoryLow?`, `allocFails?` | Uptime in seconds and free memory in bytes |
| `stackFree` | Bytes of each task's stack never used so far: `loop` (the main loop) and `watch?` (the loop watchdog, once it has started). The 10-minute `MEM` line on the console shows the same |
| `resetReason`, `restart`, `crashed?`, `crashReport?`, `crashes?` | Why it last restarted. `crashReport` (true): a crash report is saved; read it with `GET /api/events` |
| `configVersion`, `showVersion` | Change counters for the settings and the show. `showVersion` is the `base` for `POST /api/show` |
| `storage?` | Text, when the stored settings or show can't be read or saved |
| `updateTrial?`, `rolledBack?` | A new firmware is on trial, or the node went back to the previous one |
| `pullError?` | Why the last fetch of another node's firmware (`POST /api/update/pull`) failed; the node kept its firmware (0.32.0) |
| `room` | How much room the settings and the show take (0.32.0): `settings` and `show`, the most each one's text can be in bytes, and `max`, the limit for each (32768). See [How big the settings and show can grow](#how-big-the-settings-and-show-can-grow) |
| `noPassword?`, `locked?`, `apDefault?`, `meshKeySet` | Security state (`locked`: Lock the page is on, 0.31.0) |
| `receiving`, `sacnPackets`, `artnetPackets`, `otherUniverse`, `sources[]` | Console input. Each source: `name`, `kind` (`sacn`, `artnet`, `usb`, `local`, `park`, `identify`), `priority`, `lights` |
| `btSends`, `btQueue`, `sendMs`, `localPriority` | Bluetooth output and two settings |
| `btStartUs?`, `btStartUsMax?` | How long starting a Bluetooth message takes, in microseconds: the average and the longest so far |
| `bluetoothOff` | Only there (`true`) when Bluetooth failed to start: no light gets anything until the node is restarted |
| `master`, `blackout` | Grand master 0-1, blackout true or false |
| `groupMasters[]` | `id`, `level` (0-255) |
| `effects[]` | `id`, `type`, `lights[]`, `period` (seconds), `size`, `spread` (both 0-255 here) |
| `playback` | `cue` (list 1, 1-based, 0 = none), `cues`, `cueName?`, `waiting`, `fading`, and `lists[]` with `id`, `name`, `cue`, `cues`, `waiting`, `cueName?` |
| `programmer` | `count` (lights held), `editing` (look id, 0 = none), `editingName?` |
| `lights[]` | Per light: `id`, `name`, `address`, `last`, `personality`, `speed`, `white`, `rgbWhite`, `parked`, `control`, `source?`, `sentBy?`, `prog?`, and for Aputure lights `type`, `meshAddr`, `kelvin`, `colour`, `battery?`. Three value arrays, each `[dim, r, g, b, w, ct, gm, fx, fxRate]`: `out` (what the light gets, after the masters), `look` (before the masters), `local?` (what was set locally) |
| `clock` | `set`, and `local` (`YYYY-MM-DD HH:MM:SS`) and `weekday` (0 = Sunday) once the clock is set |
| `pairing` | `on`, `secondsLeft`, `bulbs[]` (`rssi`, `light`, `pairing`, `unsure?`: true when the bulb was still advertising at the end of its pairing, so it may not have taken the key; check it with Flash) |
| `aputure` | Pairing `state` and `msg?`, the Aputure sender's counters, `seqStoreFails?` (how many times in a row the sequence count couldn't be stored; while it can't, nothing goes to the Aputure lights), `taskStackFree?` (bytes of the Aputure jobs task's stack never used; only once it has started, with the first pairing, battery read or reset), and `removing[]?` (lights being removed: `id`, `state` `resetting` or `no answer`) |
| `cluster?` | In a cluster: `name`, `channel`, `wifiChannel`, `priority`, `up`, `role` (`leader`, `member`, `starting`, or `updating` while it takes new firmware), `self`, `leader`, `leaderName?`, `leaderIp?`, `version`, `synced`, counters (`framesDropped?`: messages from other members dropped because the node was behind), `results?` (commands passed on to the leader and its answers, see above), `otherFirmware?` (members heard on firmware with another cluster format: `id`, `name`, `format`), `yielding?` (true: theirs is older, so this node neither leads nor sends to lights until they are updated), `fwSend?` and `fwTake?` (firmware over the cluster link, from this node and to it: see `POST /api/cluster/firmware`), and `members[]` (the other members) |
| `leaderExtras?` | On a member: whether the leader sends its submasters, effects and parks |
| `eventCount`, `eventProblem?` | How many things have happened to the nodes so far (it moves when there is a new one: read the list with `GET /api/events`), and true while a problem among them is less than 10 minutes old |
| `adopt?`, `wifiTrial?`, `wifiJoin?`, `locateS?`, `blinkTest`, `ledTest?` | A new node waiting to be adopted, a Wi-Fi move in progress, a Wi-Fi join from the access point (see `POST /api/wifi/join`), Locate's seconds left, tests running |

### Playback and lights

All of these are `POST`, level Control, and passed to the leader by a cluster member, except
`/api/locate`.

| Path | Parameters | Notes | To leader |
| --- | --- | --- | --- |
| `/api/look/{id}/go` or `/api/scene/{id}/go` | `fade` | Recalls a scene. Without `fade`, the scene's own. `404 no such scene` | Yes |
| `/api/scene/{id}/release` or `/api/look/{id}/release` | `fade` | Releases a scene (0.30.0): the lights it holds now fade out (without `fade`, over the scene's own fade) and are let go, back to the console, or to the programmer over them. Lights another scene or a cue has taken since stay. `404 no such scene` | Yes |
| `/api/cue/go` | `list` (1-8, default 1) | Next cue (the first, if none has run). `409 no next cue` | Yes |
| `/api/cue/back` | `list` | Previous cue. `409 no previous cue` | Yes |
| `/api/cue/{n}/go` | `list` | Jump to cue `n` (1-based). `404 no such cue` | Yes |
| `/api/list/{l}/go`, `/api/list/{l}/back`, `/api/list/{l}/cue/{n}/go` | | The same on cuelist `l`. `404 no such cue list` | Yes |
| `/api/list/{l}/release`, or `/api/cue/release` with `list` | `fade` | Releases a cuelist (0.30.0): the lights its cues hold fade out (without `fade`, over the current cue's fade) and are let go, and the list goes back to before cue 1, so GO runs cue 1. `404 no such cue list` | Yes |
| `/api/fixture/{target}` | light values, `fade` | Sets lights in the programmer. No `fade` = at once | Yes |
| `/api/fire/{target}` | | Fires a one-shot built-in effect (Explosion) again | Yes |
| `/api/sleep/{target}` | | Puts Aputure lights to sleep; a new level wakes them | Yes |
| `/api/master` | `value` 0-1 (needed) | Grand master. `400` without a value, or with one that isn't a number | Yes |
| `/api/blackout` | `on`: 1 or 0, true or false, on or off (default on) | `on=0` ends it. With no parameter it turns blackout **on**; an `on` that is none of those is `400` | Yes |
| `/api/group/{id}/master` | `value` 0-1 (needed) | Group submaster. `404 no such group`, `400` without a value | Yes |
| `/api/park/{target}` | light values | Parks at what the light shows now, with the given channels replaced | Yes |
| `/api/unpark/{target}` | | | Yes |
| `/api/release` | | Stops every effect, clears the programmer, looks and cue lists, releases parks, and ends Flash and the light tests: every light goes back to the network | Yes |
| `/api/identify/{id}` or `/api/identify` with `id` | `ms` 500-120000 (default 5000), `stop=1` | Flashes one light (a single ID, not a list or group). `stop=1` with an ID ends that light's Flash and any light test on it; without one, every Flash and test (0.25.0). `404 no such light` | Yes |
| `/api/effect` | `type`, `target` (default `all`), `period` 0.1-60 s (default 2), `size` 0-1 (default 1), `spread` 0-1 (default 1) | Starts an effect: `breathe`, `chase`, `rainbow`, `flicker` or `strobe`. Answers `{"ok":true,"id":<n>}`. `409` when 8 are running | Yes |
| `/api/effect/{id}/stop`, `/api/effect/all/stop` | | `404 no such effect` | Yes |
| `/api/programmer/clear` | `fade`, `lights` (a target; none or `all` = every light) | Clears the programmer | Yes |
| `/api/locate` | `on` (default 1), `s` 5-600 seconds (default 120) | This node's blue LED on solid. `on=0` stops it. x-node | No |
| `/api/time` | `t` (Unix seconds) | Sets this node's clock, for a node with no internet (the page's **Use this device's time**). Only while the clock isn't set: `409 the clock is already set`. A member with no clock takes the cluster's from a member that has one (0.25.0) | No |

A light with no local level yet, whose present look has no colour and no white, gets white at full
when `/api/fixture` sets it, so `dim` alone lights it.

### Show and looks

| Method | Path | Parameters | Who | To leader |
| --- | --- | --- | --- | --- |
| GET | `/api/show` | | Open | No |
| POST | `/api/show` | `base` (query); body = the whole show, JSON, up to 128 KB | Admin | No |
| POST | `/api/look/record` or `/api/scene/record` | `name`, `fade` (default 2), `id`, `new` | Control | Yes |
| POST | `/api/scene/{id}/delete` | | Control | Yes |
| POST | `/api/scene/{id}/edit` | `fade` | Control | Yes |
| POST | `/api/scene/{id}/update` | | Control | Yes |
| POST | `/api/scene/{id}/set` | `name`, `fade` (0-600 s), `number` (1-999, 0.30.0: its cues, schedule events and the power-up scene follow; `409` if another scene has it) | Control | Yes |
| POST | `/api/programmer/update` | | Control | Yes |
| POST | `/api/programmer/cancel` | `fade` | Control | Yes |
| POST | `/api/powerup` | `scene` (look id, 0 = none) | Control | Yes |

- **Record** stores what every patched light shows right now (before the grand master) as a look.
  `id` 1-999: an existing look with that id is **replaced** (its name too, if `name` is given). No
  `id` or `id=0`: a new look with the next free id. `new=1` with an `id`: only if that id is free,
  else `409 look <id> already exists`. `fade` is the look's stored fade. Answers
  `{"ok":true,"id":<n>}`. `409 the show is full` at 64 looks. A name over 32 bytes is cut short.
- **Set** changes a look's name, its stored fade, or both, and nothing else in the show (the page
  uses it, so unsaved cue edits stay unsaved). A blank name keeps the name; a name over 32 bytes is
  cut short. `400` without either, or with a fade outside 0-600 s; `404 no such look`.
- **Delete** also removes the cues and schedule events that use the look, and clears the power-up
  look if it was this one. `404 no such scene`.
- **Edit** loads the look into the programmer, live. **Update** stores the programmer into look
  `{id}`; `/api/programmer/update` into the look being edited (`409 no look is being edited`).
  **Cancel** ends the edit and clears the programmer.
- **`POST /api/show`** replaces the whole show. Answers `{"ok":true,"showVersion":<n>}`.
  - With `?base=<revision>` (the `X-Show-Version` from `GET /api/show`, or `showVersion` from the
    status) it is only taken if the show is still at that revision. Otherwise `409` and nothing
    changes: `the show was changed somewhere else since this page loaded it`. In a cluster also
    `409` while the leader is still making a change this node passed on, or while this node
    hasn't got the cluster's newest show.
  - Without `base` it is taken as it is, whatever has changed since. That is only allowed without
    an `Origin` header (scripts, Companion); a browser page without `base` gets `409`.
  - `400` with the reason if the show doesn't validate.

**Show format** (`playback.cpp`). Times are seconds.

```json
{
  "powerUpScene": 0,
  "scenes": [
    {"id": 1, "name": "Warm", "fade": 2, "curve": "s",
     "lights": [[1, 255, 255, 120, 40, 0]]}
  ],
  "lists": [
    {"id": 1, "name": "Main",
     "cues": [{"scene": 1, "name": "Walk-in", "fade": -1, "delay": 0, "follow": false, "followWait": 0}]}
  ],
  "schedule": [
    {"on": true, "name": "Doors", "time": "18:30", "days": 127, "do": "look", "look": 1, "fade": -1}
  ]
}
```

- A scene light is `[id, dim, r, g, b, w]`, or with `ct, gm` added (8 values), or with
  `ct, gm, fx, fxRate` added (10 values). Values 0-255, id 1-255, `fx` 0-15.
- `curve`: `s` or `linear`. Scene `fade` 0-600. Cue `fade` 0-600, or -1 for the look's own; `delay`
  and `followWait` 0-600. A cue's `scene` must exist.
- `lists`: ids 1-8, at least one list. A top-level `cues` array is read as list 1.
- `schedule`: `time` is `HH:MM` (24 hour, the node's local time), `days` 0-127 (bit 0 = Sunday),
  `do` is `look` (with `look`, `fade`), `go` (with `list`), `cue` (with `list`, `cue`) or `release`.

### Settings

| Method | Path | Parameters | Who | To leader |
| --- | --- | --- | --- | --- |
| GET | `/api/config` | | Open | No |
| POST | `/api/config` | JSON body, up to 48 KB | Admin (some fields Risky, see above) | No |
| POST | `/api/reboot` | | Admin | No |
| GET | `/api/wifi/scan` | | Open | No |
| POST | `/api/wifi/scan` | | Admin | No |
| POST | `/api/wifi/try` | `ssid`, `pass` | Admin; x-node | No |
| POST | `/api/wifi/join` | `ssid`, `pass` | Admin | No |
| GET | `/api/token` | | Risky | No |
| POST | `/api/token/new` | | Risky | No |

- **`POST /api/config`** takes any subset of the settings; a field left out keeps its value.
  Answers `{"ok":true}`, with `"restart":true` when a network setting changed (the node restarts
  about 1.5 s later). `400` with the reason if a value is wrong, and then nothing is changed.
  - `fixtures` and `groups`, when present, **replace the whole list**. Send every light, not just
    the one being changed. A light keeps what pairing gave it (its bulb code and Aputure mesh
    details) when its `id` is unchanged.
  - To change some lights only (since 0.21.0, and what the page sends): `"lightEdits":
    [{"id":3,"name":"Pulpit"}]` changes the fields given for each light named and keeps the rest of
    it and every other light as the node has them; a light that isn't there is `400`.
    `"removeLights": [3]` removes lights and takes them out of their groups (one already gone is
    fine). A whole `fixtures` list sent from a page holding an old copy deletes the lights paired
    since.
  - Secrets are write-only: `wifiPass`, `apPass`, `adminPass`, `apiToken`, `meshKey`, `clusterKey`,
    `clusterApPass`. An empty string means "keep". `"clearAdminPass": true` removes the admin
    password; `"clearClusterApPass": true` goes back to the cluster access point's password made from
    the cluster key. `clusterApPassSet` in the answer to `GET` says whether one was chosen.
  - A restart follows a change to `name`, `wifiSsid`, `wifiPass`, `apPass`, `forceAp`,
    `apFallbackS`, the `static*` fields, `multicast`, `osc`, `oscPort`, `universe`, `sacn` or
    `artnet`.

  | Field | Type and range |
  | --- | --- |
  | `name` | 1-32 characters: a-z, 0-9 and `-` (not first or last) |
  | `wifiSsid`, `wifiPass` | Up to 32 characters; 8-63, or empty for an open network |
  | `apPass` | 8-63 characters |
  | `clusterApPass` | 8-63 characters: the cluster's access point's password, the same on every member (it's shared with the cluster, and changing it needs the admin password). Takes effect at once, without a restart |
  | `forceAp`, `apFallbackS` | true or false; 5-600 |
  | `staticIp`, `staticMask`, `staticGateway`, `staticDns` | Text; all blank = automatic (the rules are in `net_policy`, not checked here) |
  | `universe`, `startAddress` | 1-63999; 1-512 |
  | `sacn`, `artnet`, `multicast`, `osc` | true or false |
  | `oscPort` | 1024-65535 |
  | `tz`, `ntp` | 1-63 characters each (a POSIX time zone string; a time server) |
  | `localPriority`, `sendMs` | 1-200; 20-100 |
  | `bulbBusyMs`, `bulbGapMs` | While 4 or more bulbs wait for a value: each one's first send, 0 (= `sendMs`) or 5-100 ms (default 20), and the gap between them, 1-20 ms (default 3) |
  | `bulbGroupSend`, `bulbGroupKind`, `bulbGroupAddr` | Group send (since 0.35.0): true or false (default false); 0-15 (default 4); 0-255 (default 1). On, a value every bulb is due goes out as one packet with this layout instead of one per bulb. Set the layout to the one the bulb test found (`gx`, [protocol notes](protocol-notes.md#group-commands-experiment-0340)); it reaches every bulb paired into the group, so turn it on only where this node drives all of them |
  | `aputureSpeed`, `bulbSpeed` | 0-100 |
  | `otaFeed`, `otaAutoCheck` | An `https://` address up to 255 characters, or empty; true or false. The page uses them, not the node: see [Firmware update](#firmware-update) |
  | `pairGroup` | 1-255 |
  | `adminPass`, `apiToken` | Up to 64 characters each |
  | `clusterName`, `clusterChannel`, `clusterPriority` | Up to 32 characters; 1-13; 0-255 |
  | `clusterPeers` | The other members' IPv4 addresses, separated by commas (up to 200 characters; empty = none). Cluster messages go to each over the network as well as by broadcast, for a network that doesn't pass broadcasts between its access points (since 0.36.0). This node's own, not shared |
  | `fixtures[]` | `id` 1-255, `address` 1-512, `personality` (`5ch`, `4ch`, `1ch`, `7ch`, `9ch`), `name` (up to 32), `type` (`mesh` or `aputure`), `speed` (0-100, or 255 = the type's default), `white` (`auto` or `rgbonly`), `rgbWhite` `[r,g,b]`, `sentBy` (a node ID, or empty = the leader), `pos` `[x,y]` 0-255 (its place on the Programmer's map from the top left; `[]` = not placed; left out = kept; since 0.33.0). Aputure lights also `kelvin` 2000-10000 and `colour` (`hsi` or `rgb`) |
  | `groups[]` | `id` 1-255, `name` 1-32 characters, `lights` (light IDs) |

- **`POST /api/reboot`** saves anything unsaved and restarts.
- **Wi-Fi scan.** `POST` starts a scan in the background, at most one every 30 s (it answers
  `{"ok":true}` either way). `GET` returns `{"scanning":<bool>,"networks":[{"ssid","rssi","open"}]}`,
  up to 20 networks.
- **`POST /api/wifi/try`** restarts the node onto another Wi-Fi network. If it hasn't joined within
  90 s it goes back to the old one by itself. Status `wifiTrial` shows how it went.
- **`POST /api/wifi/join`** (0.27.0) joins a Wi-Fi network with the node's own access point still
  up, no restart: for first set-up from the access point. `409` with the reason unless the node is
  on its access point only, not in a cluster, with no fixed address, **Always start the access
  point** off and the access point not opened with the button. A blank `pass` for the network it
  already has keeps that network's password. Status `wifiJoin` (`state` `joining`, `joined` or
  `failed`, `ssid`, and `why` when it failed): once joined the network is saved, `ip`, `host`
  (`<name>.local`) and `closeInS` say where the node is and when the access point closes (30 s
  after joining). Not joined in 25 s: nothing is saved, the node stays on its access point.
- **`GET /api/token`** returns the API token and the access point's password. Treat the answer as
  a secret. **`POST /api/token/new`** makes a new token and returns it; the old one stops working.

### Cluster

| Method | Path | Parameters | Who | To leader |
| --- | --- | --- | --- | --- |
| GET | `/api/nodes` | | Open | No |
| POST | `/api/cluster/create` | `name` (1-32 characters) | Risky | No |
| GET | `/api/cluster/invite` | | Risky | No |
| POST | `/api/cluster/join` | `name`, `key` (32 hex characters), `channel` (1-13) | Risky; x-node | No |
| POST | `/api/cluster/leave` | | Risky | No |
| POST | `/api/cluster/firmware` | `node` (a member's 12-character ID), or `cancel`: true | Risky | No |
| GET | `/api/adopt` | | Open | No |
| POST | `/api/adopt` | `id` (the new node's 12-character ID) | Risky | No |

- **Create** makes a cluster with this node's settings and show as its first. `409` if the node
  is already in one.
- **Invite** returns what another node needs to join: `name`, `key`, `channel`, and the cluster
  access point's `apSsid` and `apPass`. Treat the answer as a secret. `409` if not in a cluster.
- **Join** is sent to the node that should join. Its own lights, settings and show are replaced
  by the cluster's at the first sync. `409` if the node's Wi-Fi is on another channel than the
  cluster. Answers `"restart":true` when the node was on its own access point.
- **Leave** keeps the node's present lights and show and stops sharing.
- **`GET /api/adopt`** lists new nodes heard nearby (`nearby[]`: `id`, `name`, `board`, `fw`,
  `code`, `rssi?`, `ageS`) and the last adoption (`job`: `id`, `name`, `state`). **`POST`** sends
  that node this node's Wi-Fi and cluster. `409` with the reason if it can't.
- **`POST /api/cluster/firmware`** `{"node": "<member ID>"}` sends this node's running firmware to
  that member over the cluster link (ESP-NOW, 0.39.0): no shared network needed. The member takes it
  only if it is for the same board and newer than its own, writes it while it keeps running, checks
  its SHA-256, installs it on trial and restarts. `409` with the reason if it can't start (not
  heard, already sending one, an update running here). The first time after a restart the node reads
  its image to work out the checksum (about a second). `{"cancel": true}` stops a send; the member
  keeps its firmware. How it goes is in the status, `cluster.fwSend` here and `cluster.fwTake` on the
  member: `node`, `name`, `state` (`offering`, `sending`, `checking`, `done`, `failed`), `fw`,
  `size` and `done` (bytes), `why?`, and `ageS` (since it ended, or started). A member on older
  firmware doesn't answer: it fails after 10 s saying so. Either side gives up after 15 s without
  hearing the other.

### Backup and restore

| Method | Path | Parameters | Who | To leader |
| --- | --- | --- | --- | --- |
| POST | `/api/backup` | `password` (at least 6 characters) | Risky | No |
| POST | `/api/restore` | JSON body `{"backup": {...}, "password": "..."}`, up to 192 KB | Risky | No |
| POST | `/api/factory-reset` | `confirm=RESET` | Risky | No |

- **Backup** answers with the backup file itself: one JSON object holding the settings, lights and
  show, with the secrets encrypted under the password you give. Save the response body as it is.
- **Restore** wants that object under `backup` (as JSON, not as a string) and its password. It
  replaces everything on the node, then restarts (`{"ok":true,"restart":true}`). `400` with the
  reason otherwise: `not valid JSON`, `that file isn't an AetherNode backup`,
  `wrong backup password`, `the backup is damaged`, or a setting that doesn't validate.
- **Factory reset** erases the settings and the show (the mesh key included) and restarts.
  Without `confirm=RESET` it answers `400 send confirm=RESET`.

### Firmware update

| Method | Path | Parameters | Who | To leader |
| --- | --- | --- | --- | --- |
| POST | `/api/update` | A form upload (`multipart/form-data`) with the firmware file | Risky; x-node | No |
| GET | `/api/firmware/plan` | | Open | No |
| POST | `/api/firmware/ticket` | | Risky | No |
| GET | `/api/firmware/self` | Header `X-AetherNode-Ticket`, or the login | Risky; x-node; or a ticket | No |
| POST | `/api/update/pull` | `from`, `ticket`, `fw`, `board` | Risky; x-node | No |

- **`POST /api/update`** takes the `-ota.bin` file for the node's board as a form upload, and
  nothing else (`415` otherwise). The page and the docs name the field `firmware`; the handler
  does not look at the name. On success it answers `{"ok":true,"restart":true}` and restarts into
  the new firmware on trial (status `updateTrial`; `rolledBack` if it went back).
  - Limits: 1,966,080 bytes (the app slot), 4 minutes in all, and it is cut off after 10 s with
    nothing arriving.
  - While it uploads the node does nothing else: lights hold, the WebSocket is closed.
  - Errors are `400`: `update failed: <reason> (the node keeps its current firmware)`, or
    `no firmware file in the request`.
  - Without a valid login the upload is refused from its header and the connection closed (see
    [Answers and errors](#answers-and-errors)). Check the login first with `GET /api/auth`.
- **The update feed is read by the page, not the node** (0.26.0). The browser fetches the feed
  (`otaFeed`), downloads the board's file, checks its size and sha256, and uploads it with
  `POST /api/update`. The node never goes to the internet for an update, and doesn't look for one
  by itself; `otaAutoCheck` makes the page look when it opens and every 6 hours while it stays
  open. `GET /api/ota`, `POST /api/ota/check` and `POST /api/ota/install` are gone: the node's
  HTTPS download needed a TLS connection's memory and about 210 KB of the firmware's space.
- **Nodes bring each other up to date** (0.32.0). A node gives out its own firmware, and a node on
  older firmware for the same board fetches it over the local network and installs it like an
  upload: the same board check, trial, health check and rollback. The page's **Bring every node
  up to this one's version** button does this for every node on the Nodes list, one at a time.
  - **`GET /api/firmware/plan`** answers `{"name","ip","fw","board","steps":[{"name","ip","fw"}],
    "skipped":[{"name","why"}]}`: the nodes to bring up, in order, and the ones left as they are,
    and why (another board, up to date, newer, a version that can't be read, no address, still on
    trial from its last update, two devices answering as it). Only nodes on this node's board with
    older firmware are steps, never the other board. A cluster's leader goes last; the rest by name.
  - **`POST /api/firmware/ticket`** gives `{"ticket","expiresS","fw","board"}`: 32 hex characters
    that let other nodes fetch this node's firmware for 20 minutes without its login. Each ticket
    replaces the last; a restart forgets it.
  - **`GET /api/firmware/self`** is this node's running firmware: the image in its app slot, the
    same bytes as the board's `-ota.bin`. Headers `X-AetherNode-Version`, `X-AetherNode-Board` and
    `X-AetherNode-MD5`. It needs the ticket in `X-AetherNode-Ticket` or the admin login. The first
    time after a restart the node checks its image before it answers (a second or two). While it
    sends (about 20-40 s on Wi-Fi) the node does nothing else, as for an upload.
  - **`POST /api/update/pull`** asks this node to fetch the firmware of the node at `from` (a
    private IPv4 address, not its own) with `ticket`. `fw` and `board` are what that node said it
    has. `409` with the reason if this node won't take it: another board, not newer than its own,
    or an update already running. Otherwise it answers `{"ok":true,"pulling":true}`, fetches it,
    checks the board again from the header and the image, checks the MD5, and restarts onto it on
    trial. If the fetch fails it keeps its firmware and shows why in status `pullError`.
  - A node from before 0.32.0 has no `/api/update/pull` (`404`). The page then reads
    `/api/firmware/self` and uploads it to that node with `POST /api/update`, as Update all does.
  - With an admin password set, the ticket, the pull and an upload need the login like any
    firmware change. The page sends its session, which every member of the cluster takes; a node
    with another password is asked for once. The member fetches with the ticket alone: it has no
    login of its own on the node it fetches from.
  - A node from before 0.31.0 with no admin password takes firmware only over its own access
    point (`423`): set a password on the node you're on, and its cluster's members take it.

### Pairing and Aputure

| Method | Path | Parameters | Who | To leader |
| --- | --- | --- | --- | --- |
| POST | `/api/pairing` | `on` (default 0) | Admin | No |
| POST | `/api/aputure/pair` | | Admin | No |
| POST | `/api/aputure/remove` | `id` (light ID), `force` (default 0) | Admin | No |

- **Pairing** turns BR Mesh pairing mode on or off. With no parameter it turns it **off**.
  `409` with the reason if it can't start: `no mesh key on this node yet`, `an Aputure light is
  being paired or read: try again in a moment`, or `the radio wouldn't start listening for bulbs`
  (before 0.24.0 that last one answered OK and pairing mode heard nothing). Status `pairing` shows
  the bulbs seen and the seconds left.
- **Aputure pair** starts pairing the nearest Aputure light; watch status `aputure.state` and
  `aputure.msg`. `409` with the reason if it can't start.
- **Aputure remove** resets the light so it can be paired again. It answers `202`
  `{"ok":true,"resetting":true}` and the light stays in the settings until it answers the reset;
  status `aputure.removing` shows it meanwhile, as `no answer` if it didn't. `force=1` removes it
  from the settings at once whether or not it answered (it may then still be paired to this node's
  network: reset it in its own menu). `404 no such Aputure light`, `409` if the node is busy with
  other Aputure lights. Before 0.24.0 it removed the light at once, as the reset went out.

### Tests and diagnostics

All Admin except the two `GET`s. None is passed to the leader. `{id}` is one light ID, 1-255.

| Method | Path | Parameters | Notes |
| --- | --- | --- | --- |
| POST | `/api/blinktest/{id}` | `hz` 1-25 (default 5), `stop=1` | Blinks the light at that rate for 5 s. Starting or stopping it ends the other tests too |
| POST | `/api/ledtest/{id}` | `stop=1` | Steps the light through 8 raw commands, 2 s each. Status `ledTest` shows the step |
| POST | `/api/rawtest/{id}` | `mode` (`color` or `white`), `bri` 1-127, `r`, `g`, `b`, `warm`, `cold` 0-255, `stop=1` | Sends one raw command and holds the light for 60 s after the last one |
| POST | `/api/whitematch/{id}` | `stop=1` | Flips the light between its white LEDs and its RGB white every 1.5 s, for 60 s |

Starting a test on a light ends any other test on it; `stop=1` on the LED test, the command tester
or the white match ends that test and lets go of its light only (0.25.0: each stop let go of every
held light but left the other tests sending).
| POST | `/api/sidus` | `cmd` (query or form): `selftest` or `scan` | Runs an Aputure radio diagnostic |
| GET | `/api/sidus` | | Open. The diagnostic's output, as plain text |
| GET | `/api/changelog` | | Open. The release notes built into the firmware (gzip JSON) |

### OPTIONS

`OPTIONS` (the browser's preflight, answered `204` with the CORS headers) is registered on
`/api/auth`, `/api/status`, `/api/update`, `/api/update/pull`, `/api/firmware/self`, `/api/locate`,
`/api/cluster/join` and `/api/wifi/try`.

## WebSocket: live status, port 81

`ws://<node-ip>:81/`

- **What it sends:** text frames, each one the complete status JSON, exactly what
  `GET /api/status` returns. There are no partial updates and no other message types.
- **How often:** the node looks every 250 ms. It sends when something in the status changed, so
  at most 4 times a second, and otherwise once a second. Counters and readings (uptime, free
  memory, packet counts, signal strength, ages and the like) don't count as a change, so a quiet
  node sends once a second (0.26.0; before, nearly every look sent).
- **One way only.** Anything a client sends is ignored, except a close frame, which closes the
  connection. Pings are not answered.
- **No login and no `Origin` check.** Anyone who can reach port 81 gets the status. The path is
  not looked at.
- **How many:** 3 connections at once. A fourth gets `HTTP/1.1 503 Busy`. At most 2 handshakes are
  in progress at a time; a third connection arriving in that moment is closed.
- **Handshake:** the request header must be at most 1024 bytes and complete within 600 ms.
- **Slow clients are dropped.** If a frame can't be written in one go the connection is closed;
  reconnect. The same happens during a firmware upload: every client is dropped and the port is
  closed until it ends.
- A status larger than 65,535 bytes can't be sent as one frame and the client is dropped instead.
  If the connection keeps closing on a large rig, poll `GET /api/status`.

## OSC

UDP, port **8000** by default. Settings: `osc` (on or off, on by default) and `oscPort`
(1024-65535). Changing either restarts the node. In a cluster each node keeps its own.

**OSC checks nothing about the sender.** There is no password, no token and no list of allowed
senders. The admin password does not apply to it. Anyone who can send UDP to the port can run
cues, recall looks, move the masters, black out and release. On a network you don't trust, turn
OSC off.

The node never replies. A packet it can't read, an unknown address or a bad argument is dropped
silently.

### Addresses

An `/aether` prefix is optional on every address (`/aether/cue/go`).

| Address | Arguments | Does |
| --- | --- | --- |
| `/cue/go` | | Next cue on list 1 |
| `/cue/go` | `n` | Go to cue `n` (1-99999) on list 1 |
| `/cue/<n>/go` | | Go to cue `n` on list 1 |
| `/cue/back` | | Previous cue on list 1 |
| `/list/<l>/go` | optional `n` | Next cue, or cue `n`, on list `l` (1-8) |
| `/list/<l>/back` | | Previous cue on list `l` |
| `/list/<l>/cue/<n>/go` | | Cue `n` on list `l`. `/list/<l>/<n>/go` is read the same way |
| `/look/<n>/go` or `/scene/<n>/go` | optional fade | Recall scene `n` (1-65535). Without a fade, the scene's own |
| `/look/<n>/release` or `/scene/<n>/release` | optional fade | Release scene `n` (0.30.0) |
| `/cue/release`, `/list/<l>/release` | optional fade | Release cuelist 1, or `l` (0.30.0) |
| `/master` | level | Grand master |
| `/group/<n>/master` | level | Group `n`'s submaster (1-255) |
| `/blackout` | optional number | No argument, or 0.5 and above: on. Below 0.5: off |
| `/release` | | Stops every effect, clears the programmer, looks and cues, releases parks |
| `/effect/stop` | | Stops every effect |
| `/light/<target>/<channel>` | level, optional fade | Sets one channel. `<channel>` is `dim` or `intensity`, `red` or `r`, `green` or `g`, `blue` or `b`, `white` or `w` |
| `/light/<target>/rgb` | `r` `g` `b` (levels), optional fade | Sets the colour |

`<target>` is the same as in the HTTP paths: `4`, `1,2,5`, `g2`, `1,g2` or `all`.

There is no OSC form for: park and unpark, identify, recording or editing looks, starting an
effect, colour temperature, tint, built-in effects, clearing the programmer, or Locate. Use HTTP.

### Arguments

- **Types read:** int32 (`i`), float32 (`f`), string (`s`), and `T` / `F`. A message with any
  other type tag (a blob, a double, a 64-bit int) is dropped whole.
- **A number** is an int, a float, a string that reads as a number, `T` (1) or `F` (0).
- **A level** is a float from 0 to 1, or an int from 0 to 255. The type decides which:
  - float `1.0` is full; int `1` is 1 out of 255. Send floats if the sender can't be told which
    it uses.
  - a string is read as a float 0-1.
  - `T` and `F` count as the ints 1 and 0, so `T` as a level is 1 out of 255, not full.
  - out-of-range values are clamped.
- **A fade** is in seconds, 0-600. Outside that range the whole message is dropped. Without one,
  a light channel changes at once and a look uses its own fade.
- Extra arguments are ignored.

### Packets

- A packet must be a multiple of 4 bytes and fit the node's 512-byte read buffer.
- Bundles work, nested up to 5 deep. Their messages run in order. Time tags are ignored: every
  message runs when it arrives.
- A message that fails inside a bundle is skipped; the others still run.
- **On a cluster member** the whole packet is passed to the leader over the cluster link, if it is
  225 bytes or less. A longer one is dropped. A member that is still joining drops OSC.

## Limits

| What | Limit | Where it is set |
| --- | --- | --- |
| Looks (scenes) | 64; ids 1-999 | `Playback::kMaxScenes` |
| Cues | 100, across every list | `Playback::kMaxCues` |
| Cue lists | 8; ids 1-8 | `Playback::kMaxLists` |
| Schedule events | 32 | `Playback::kMaxEvents` |
| Effects running at once | 8 | `Effects::kMax` |
| Groups | 32; ids 1-255 | `kMaxGroups` |
| Lights | IDs 1-255. Each needs its channels inside one 512-channel universe with no overlap: 102 five-channel lights | `validateConfig` |
| Sources merged at once | 8 consoles (sACN, Art-Net, USB), plus the node's own layers (local, park, identify), which always have room. A new console is ignored while 8 are in (0.25.0: consoles could fill every place and lock out park, Flash and the looks) | `Merger::kNetSources` |
| Live pages (WebSocket) | 3 | `kLiveClients` in `web.cpp` |
| Cluster members | 16 others, so 17 nodes | `cluster::kMaxMembers` |
| Nodes in the node list | 32 others | `peers::kMaxPeers` |
| Names of looks, cues, cue lists, schedule events | 32 bytes; longer is cut short | `clipUtf8` |
| Names of lights and groups | 32 bytes; longer is refused | `validateConfig` |
| Node name | 1-32 characters, a-z 0-9 `-` | `validateConfig` |
| Cluster name | 1-32 characters | `validateConfig` |
| Admin password, API token | 64 characters each | `validateConfig` |
| Wi-Fi and access-point passwords | 8-63 characters | `validateConfig` |
| Backup password | At least 6 characters | `handleBackup` |
| Fade, cue delay, follow wait | 0-600 s | `playback.cpp`, `fadeArgMs` |
| Effect period | 0.1-60 s | `handleEffect` |
| An ordinary request (header and body) | 4096 bytes | `web_guard::kWindow` |
| Show, as a `POST /api/show` body | 128 KB | `kMaxShowBody` |
| Settings, as a `POST /api/config` body | 48 KB | `kMaxConfigBody` |
| Restore body | 192 KB | `kMaxRestoreBody` |
| Shared settings and show together, in a cluster | 64 KB, and less on a member short of memory (it then keeps its own and shows as out of step) | `cluster::kMaxBlob` |
| Firmware upload | 1,966,080 bytes; 4 minutes; 10 s of silence | `kMaxUploadBytes`, `kMaxUploadMs`, `kUploadSilentMs` |
| Time for a request to arrive whole | 2 s | `web_guard::kRequestMs` |
| A command a member passes to the leader | 226 bytes (path, query and body) | `cluster::kMaxControl` |
| OSC packet | 512 bytes; 225 through a cluster member | `main.cpp`, `cluster::kMaxControl` |
| WebSocket handshake | 1024 bytes, 600 ms | `web_guard::kWsMaxHeader`, `kWsHandshakeMs` |
| Wi-Fi scan | One every 30 s; 20 networks listed | `kScanEveryMs`, `handleScan` |
| Update feed | `https://` address up to 255 characters (the page reads up to 16 KB of it) | `ota_feed::validUrl`, `ota.js` |

The show and settings size limits above are for the request. What a node keeps is held to less:
see the next section.

### How big the settings and show can grow

From 0.32.0 a node refuses a change that would make its settings or show bigger than it can keep,
before it changes anything, with a `409` that says why and what to do: recording or updating a
look, renaming one, `POST /api/show`, `POST /api/config`, adding a light from pairing (pairing mode
is turned off, and the light is left out, with a line in the console), and starting pairing. The
page shows how full each is under Room on the status list. Nothing that makes them smaller is
refused, so a node that is over a limit already (a show from older firmware, a restored backup)
still loads, runs and can be trimmed.

| Limit | What | Why |
| --- | --- | --- |
| 32 KB of settings, 32 KB of show | The JSON text of each (`room.settings`, `room.show`) | The 128 KB filesystem holds both, and a save writes a new copy beside the old one first |
| Free memory | A change that grows either is taken only if the node could still read it back: about 4 times the text, plus 6 KB, free now, and a block as big as the text plus 1 KB. In a cluster, for the settings and show together | Reading a file back holds the text, the parsed document and what is built from it at once |
| 64 KB in a cluster | The settings and show together | A cluster passes both on as one version (`cluster::kMaxBlob`) |

What each thing adds to the text, at most (a 32-character name counts 34):

| Item | Bytes |
| --- | --- |
| A light in the settings | 96 + name; + 8 + its bulb code; + 28 in a cluster; + 12 with a speed of its own; + 123 for an Aputure light; + 16 placed on the map. 351 at most |
| A group | 32 + name, + 4 for each light in it |
| A look (scene) | 72 + name, + 26 for each light in it (42 with white and an effect) |
| A cue list | 40 + name |
| A cue | 112 + name |
| A schedule event | 128 + name |

So 64 looks of 102 lights with every value set, and long names, need about 280 KB: more than any
node keeps. Memory is usually the tighter limit: with about 90 KB free a node takes settings and
show of about 20 KB together in a cluster, or each on its own alone. With 100 lights a node keeps about 7-12 looks that hold every light, or many more
that hold a few. In memory at run time each light also takes about 0.5-1 KB, so a node adds a light
from pairing only if 1 KB more is free than the settings need.

## Worked examples

Placeholders: `<node-ip>`, `<admin-password>`, `<api-token>`, `<backup-password>`. The commands are
written for a POSIX shell. In Windows PowerShell use `curl.exe` and mind the quoting of JSON.

`-f` makes curl fail on an error status instead of saving the error text as if it were the result.

### Take a backup

```sh
curl -f -u admin:<admin-password> \
  --data-urlencode "password=<backup-password>" \
  -o aethernode-backup.json \
  http://<node-ip>/api/backup
```

The response body is the backup file. On a node with no admin password leave out `-u`.

### Restore it

The node wants `{"backup": <the file's JSON>, "password": "..."}`. With `jq`:

```sh
jq -n --slurpfile b aethernode-backup.json --arg p "<backup-password>" \
  '{backup: $b[0], password: $p}' > restore.json

curl -f -u admin:<admin-password> \
  -H "Content-Type: application/json" \
  --data-binary @restore.json \
  http://<node-ip>/api/restore
```

Answers `{"ok":true,"restart":true}` and restarts about a second later. Everything on the node is
replaced, the admin password included: afterwards the login is the one in the backup.

### Upload firmware

```sh
curl -f -u admin:<admin-password> http://<node-ip>/api/auth

curl -u admin:<admin-password> \
  -F firmware=@aethernode-<version>-<board>-ota.bin \
  http://<node-ip>/api/update
```

The first line checks the login, because a refused upload is closed without being read. The
upload answers `{"ok":true,"restart":true}`; then poll `GET /api/status` until `firmware` shows
the new version. The newest release's files are listed in the update feed,
`https://austinjbg.github.io/aethernode/ota/latest.json`.

### Record a look, then recall it

Set the lights (from a console, the page, or `/api/fixture`), then:

```sh
curl -f -X POST -H "Authorization: Bearer <api-token>" \
  "http://<node-ip>/api/look/record?name=Warm&fade=3"
```

Answers `{"ok":true,"id":4}` (on a cluster member `202` `{"ok":true,"via":"leader","seq":41}`: read the new look
from `GET /api/show`). Recall it with a 2 s fade:

```sh
curl -f -X POST "http://<node-ip>/api/look/4/go?fade=2&token=<api-token>"
```

To record over an existing look, add `&id=4`. On a node with no admin password the token can be
left out.

### Run a cue

```sh
curl -f -X POST -H "Authorization: Bearer <api-token>" http://<node-ip>/api/cue/go
curl -f -X POST -H "Authorization: Bearer <api-token>" http://<node-ip>/api/cue/back
curl -f -X POST -H "Authorization: Bearer <api-token>" http://<node-ip>/api/list/2/cue/3/go
```

`409 no next cue` at the end of the list. The same from OSC, to UDP port 8000: `/cue/go`,
`/cue/back`, `/list/2/cue/3/go`.

### Change the show file without undoing someone else's change

```sh
curl -s -D show-headers.txt -o show.json http://<node-ip>/api/show
# edit show.json; take the number after X-Show-Version: in show-headers.txt

curl -f -u admin:<admin-password> \
  -H "Content-Type: application/json" \
  --data-binary @show.json \
  "http://<node-ip>/api/show?base=<show-version>"
```

`409` means the show changed in between: fetch it again and redo the edit.
