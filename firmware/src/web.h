// Control page and HTTP API, served by the node itself (no internet needed).
//
// Setup:     GET /, GET /api/status, GET|POST /api/config, POST /api/pairing {"on":true},
//            POST /api/reboot, GET /api/wifi/scan, GET /api/token, POST /api/token/new
// Playback (SPEC "API for Companion"); values as query args (?dim=255&fade=2) or a JSON body:
//   POST /api/scene/{id}/go?fade=2      recall a scene (fade in seconds; default the scene's)
//   POST /api/cue/go, /api/cue/back     cue list GO / BACK; /api/cue/{n}/go jumps to cue n (1-based)
//   POST /api/fixture/{id|all}          dim, r, g, b, w (0-255, missing = unchanged), fade;
//                                       kelvin (2000-10000, 0 = the light's own) or ct (0-255), gm (-10..10)
//   POST /api/master?value=0.8          grand master 0-1;  POST /api/blackout?on=1
//   POST /api/park/{id}                 dim, r, g, b, w;   POST /api/unpark/{id}
//   POST /api/release                   clear all: programmer, looks, cues, effects and parks
//                                       hand back to the network
//   POST /api/programmer/clear?fade=1&lights=1,2,g3   clear the programmer (all, or these lights)
//   POST /api/scene/{id}/edit           the look goes into the programmer, live, to change
//   POST /api/programmer/update         store the programmer in the look being edited
//                                       (/api/scene/{id}/update: in that look); /cancel drops it
//   POST /api/identify/{id}             flash for 5 s (ms=..., stop=1)
//   POST /api/group/{id}/master?value=  group submaster 0-1
//   POST /api/effect {type,target,period,size,spread}, POST /api/effect/{id|all}/stop
//   POST /api/list/{id}/go, /back, /cue/{n}/go   cue list id (/api/cue/... is list 1, or ?list=)
// OSC on UDP (default 8000): see aether/osc.h
// Show:      GET|POST /api/show, POST /api/scene/record {"name","fade","id"},
//            POST /api/scene/{id}/delete, POST /api/scene/{id}/set {"name","fade"},
//            POST /api/powerup?scene=3 (0 = none)
// Aputure:  POST /api/aputure/pair (then watch status "aputure"), POST /api/aputure/remove?id=
//            (resets the light so it can pair again, and removes it). GET|POST /api/sidus: diagnostics.
// Cluster:  POST /api/cluster/create {name}, GET /api/cluster/invite (admin, this page only),
//            POST /api/cluster/join {name,key,channel} (from a member's page), POST /api/cluster/leave.
//            Status "cluster": members, leader, version, synced. See cluster_link.h.
//            POST /api/wifi/try {ssid,pass}: move to another Wi-Fi, back to the old one by itself
//            if it isn't joined in 90 s (the page sends it to every member). Status "wifiTrial".
// Updates:  POST /api/update (upload a .bin). The page reads the update feed and uploads the
//            board's file itself (web/ota.js): the node downloads nothing.
// Nodes:    GET /api/nodes: this node and the others on the network (see aether/peers.h). It and
//            /api/status, /api/update answer other nodes' pages too (CORS, private addresses only).
// With an admin password set, every POST needs it (basic auth, user "admin"). The API token
// (?token=... or "Authorization: Bearer ...") is enough for the routes that run the show, and
// only those. Every route, with who may call it: docs/api.md.
#pragma once

#include <functional>
#include <string>

#include "aether/brmesh_driver.h"
#include "aether/config.h"
#include "aether/node_core.h"
#include "aether/pairing.h"
#include "aether/sidus.h"
#include "aether/peers.h"
#include "aether/playback.h"
#include "net.h"
#include "settings_store.h"
#include "show_store.h"

namespace aether {

struct WebContext {
  NodeConfig *cfg;
  SettingsStore *store;
  NodeCore *node;
  BrMeshDriver *drv;
  const bool *bluetoothUp = nullptr;  // false: Bluetooth hasn't started (yet), so no light gets anything
  const SidusDriver *sidus;  // the Aputure lights' sender, for its counts
  Pairing *pairing;
  Net *net;
  Playback *playback;
  Show *show;
  ShowStore *showStore;
  const uint32_t *configVersion;  // bumped on every settings change, so open pages reload them
  // The show's revision on this node: it changes with every change to the show (from a page,
  // Companion or the cluster), so open pages reload it, and a page's whole-show save is only
  // taken on top of the revision it loaded. It starts at a random number, so one from before a
  // restart doesn't match.
  uint32_t *showVersion;
  std::function<const char *(bool)> setPairingMode;  // why it couldn't start, or nullptr
  std::function<bool()> pairingMode;
  std::function<uint32_t()> pairingSecondsLeft;
  std::function<void()> configChanged;  // settings edited: rebuild the patch, mark for saving
  std::function<std::string()> startAputurePairing;  // "" once started, else what's wrong
  const peers::Table *peers;              // the other nodes heard
  std::function<peers::Info()> selfInfo;  // this node, as its heartbeat says
  // Locate: the blue status LED on solid for this long (0 = stop), and the seconds left
  std::function<void(uint32_t ms)> locate;
  std::function<uint32_t()> locateSecondsLeft;
  // An update started (true: quiet the radios, tell the cluster) or failed (false: back to normal)
  std::function<void(bool)> updating;
};

class Web {
 public:
  void begin(const WebContext &ctx);
  void loop();
  // An OSC packet from the network (see aether/osc.h). A cluster member passes it to the leader
  // (fromMember: the leader running one a member passed on).
  void onOsc(const uint8_t *buf, size_t len, bool fromMember = false);
  // Leader: run a command a member passed on (see cluster_link::sendControl); an HTTP code
  int runControl(const std::string &cmd);
  // Taking over from the last leader
  void setMaster(uint8_t level, bool blackout);
};

}  // namespace aether
