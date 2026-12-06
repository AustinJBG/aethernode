// The cluster link on the ESP32 (see aether/cluster.h): ESP-NOW broadcasts on the Wi-Fi channel,
// sealed with AES-CCM and the cluster key; the frame counter and the shared data's version kept
// in NVS; and the glue that keeps this node's shared settings and show the same as the other
// members'. The shared data is "<length of the settings JSON>\n<settings JSON><show JSON>".
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "aether/adopt.h"
#include "aether/cluster.h"
#include "aether/config.h"
#include "aether/fw_link.h"
#include "aether/hal.h"
#include "aether/node_core.h"
#include "aether/playback.h"

namespace aether {
namespace cluster_link {

struct Hooks {
  // This node's own settings changed here (the cluster channel it found or followed): save them
  std::function<void()> saveSettings;
  NodeConfig *cfg;
  Show *show;
  const Clock *clock;
  LogSink *log;
  // Another member's settings and/or show were applied over ours: rebuild, save what changed (only
  // that half: O-06). `inputs` = the network inputs changed (universe, sACN, Art-Net, OSC), so the
  // listeners must restart.
  std::function<void(bool settings, bool show, bool inputs)> applied;
  // The settings and the show are on the flash as they are in memory (nothing waiting to be
  // saved). The cluster version is only stored once they are: see g_versionDue.
  std::function<bool()> dataSaved;
  // Moves whenever the settings or the show change or are saved: our data is only written out to
  // compare when it has (and once a minute), O-03
  std::function<uint32_t()> changes;
  // Our Sidus address moved (another member had it): rebuild, save
  std::function<void()> sidusMoved;
  // Release 2: the show runs on the leader
  NodeCore *node;
  Playback *playback;
  std::function<uint32_t()> ip;  // this node's IPv4 (first octet in the top byte), 0 = none
  // Leader: run a member's command (see sendControl), return an HTTP code
  std::function<int(const std::string &cmd)> control;
  // The last leader's master and blackout, taken over when this node becomes the leader
  std::function<void(uint8_t master, bool blackout)> setMaster;
  // ---- adopting new nodes over ESP-NOW (aether/adopt.h) ----
  // On a network (Wi-Fi joined, or Ethernet up)
  std::function<bool()> onNetwork;
  // Phones or laptops on this node's own access point (it doesn't hop channels while there are)
  std::function<int()> apClients;
  // This new node was adopted: check the credentials and take them (store, then restart). False
  // to refuse. Runs inside loop(): don't restart from it.
  std::function<bool(const adopt::Creds &c)> adopted;
  std::string board, firmware;  // for the beacon
  // ---- node health ----
  // This node's, sent in each Hello. batteries: with its battery lights' readings (only the link
  // is needed once a second for the events)
  std::function<cluster::Health(bool batteries)> health;
  // Seconds since this node heard that node's Wi-Fi heartbeat (by its name), -1 = not heard
  std::function<int(const std::string &name)> wifiAgeS;
  // ---- pairing asked for by another node (0.38.0) ----
  // Turn this node's pairing mode on or off: why it couldn't start, or nullptr
  std::function<const char *(bool on)> setPairing;
  // This node's pairing now: on, seconds left, new bulbs heard, of those paired
  std::function<cluster::PairMsg()> pairing;
  // ---- firmware over the cluster link (0.39.0) ----
  // New firmware is the boot image (taken from another node): save what's waiting, and restart
  std::function<void()> restart;
};

// Something that happened to a node (this one or another member): what, and the likely cause
struct Event {
  uint32_t atMs = 0;
  int64_t at = 0;  // wall clock (s), 0 = the clock wasn't set
  uint8_t level = 0;  // 0 info, 1 warning, 2 problem
  std::string text;
};

void begin(const Hooks &h);
// After a cluster field, the name or the priority changed (create, join, leave, a settings edit)
void reconfigure();
// Made a new cluster here: our settings and show become its first version
void created();
// Joined a cluster: take the others' settings and show (ours are replaced on the first sync)
void joined();
// A change was just made here: look for it at the next pass, not up to 2 s from now (the sooner
// it is out, the smaller the chance someone saves over it from another node)
void checkNow();
void loop();

const cluster::Core &core();
// The channel the Wi-Fi is on now (a new cluster uses it)
uint8_t wifiChannel();
// This node's ID on the link (its Wi-Fi MAC)
uint64_t selfId();
// Cluster frames taken from and sent over the network (0.36.0)
uint32_t netIn();
uint32_t netOut();

// ---- release 2: the leader runs the show ----
// Another node leads: control here (the page, Companion, OSC) goes to it, over the link
bool forwardControl();
// A command for the leader: "/api/...?query\n<body>", or "\x01" and an OSC packet. Returns its
// sequence number; 0 if it's too long for a frame (cluster::kMaxControl) or there's no leader to
// send it to. What the leader answered shows in core().controlResults().
uint16_t sendControl(const std::string &cmd);
// "leader", "member", "starting" (listening before it may lead) or "" (not in a cluster)
const char *role();
// The node that sends to this light now (0 = not in a cluster)
uint64_t ownerOf(uint8_t lightId);
// This node gives way to a member on older firmware with another frame format (it neither leads
// nor sends to lights): see cluster::Core::yielding
bool yielding();
// Member: what the leader's show is doing, for this node's page. False when this node leads,
// isn't in a cluster, or hasn't heard the leader yet.
bool liveValue(uint8_t lightId, FixtureValues &out);
bool liveState(cluster::ShowState &out);
// Member: the leader's look for a light (before the masters), what the page edits from
bool liveLook(uint8_t lightId, FixtureValues &out);
uint32_t leaderIp();  // 0 when this node leads, or the leader isn't on a network

// An update started (true) or failed (false): tells the cluster at once, ignores its frames meanwhile
void updating(bool on);
// True from the start of an update until it fails or the node restarts into the new firmware.
// The node takes no part in the cluster meanwhile (no frames in or out, nothing sent to lights).
bool isUpdating();

// The last few events, oldest first
const std::vector<Event> &events();
// Events so far (it moves with each one)
uint32_t eventCount();
// Frames from the radio dropped because loop() hadn't taken the ones before (O-15)
uint32_t framesDropped();

// ---- pairing on another node (0.38.0) ----
// Turns pairing mode on or off at a member: a bulb is paired by the node in reach of it. Stays on
// for 5 minutes (sent again each second); off at the member too when it stops hearing this node.
// False if that node isn't a member heard now.
bool pairAt(uint64_t member, bool on);
struct RemotePairing {
  uint64_t id = 0;     // the member (0 = none yet)
  bool wanted = false;  // on, as asked from here
  cluster::PairMsg said;  // its last answer
  uint32_t saidMs = 0;    // when (0 = no answer yet)
};
const RemotePairing &remotePairing();
// The node that turned this node's pairing on from afar (0 = none)
uint64_t pairingFrom();

// ---- firmware over the cluster link (0.39.0, aether/fw_link.h) ----
// Sends this node's running firmware to member `id` over ESP-NOW: it takes it if it's for the same
// board and newer than its own, installs it and restarts. False, with why, if it can't start.
// (The first time, the node reads its whole image to work out its SHA-256: about a second.)
bool sendFirmware(uint64_t id, std::string &err);
void cancelFirmware();
struct FwTransfer {
  fw_link::Progress p;
  std::string name;  // the other node
};
FwTransfer firmwareSending();  // from this node
FwTransfer firmwareTaking();   // to this node
// Firmware is arriving here over the link (or is in, and the node is about to restart): an upload
// or a fetch must wait, Update is taken
bool takingFirmware();

// ---- adopting new nodes ----
// This node is new (no network set, not in a cluster): it says so over ESP-NOW until adopted
const adopt::NewNode &newNode();
// This node is on a network or in a cluster: the new nodes it hears, and adopting one
const adopt::Scout &scout();
// Sends a new node we hear this node's Wi-Fi (if it's on Wi-Fi) and cluster (if it's in one)
bool adoptNode(uint64_t id, std::string &err);

}  // namespace cluster_link
}  // namespace aether
