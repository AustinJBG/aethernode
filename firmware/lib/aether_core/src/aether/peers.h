// Other AetherNodes on the network. Pure C++.
//
// Every node broadcasts a small heartbeat (JSON over UDP, port kPort) every few seconds with what
// the Nodes list shows: names, firmware, board, signal, uptime, lights. Each node keeps the ones
// it hears in a PeerTable and forgets a node that goes quiet. Nothing in it is secret.
//
// Anyone on the network can send a heartbeat. A node in a cluster signs its own (0.22.2, A-48):
// the last field is "sig", 16 hex digits, the first 8 bytes of an HMAC-SHA256 with the cluster key
// over the text before it (with its "}" put back). A row signed by our own cluster is kept ahead of
// the rest: an unsigned heartbeat can't take it over while it's live, and when the table is full the
// row heard longest ago among the unsigned ones makes room (a flood of made-up nodes used to keep
// real ones out of the list).
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace aether {
namespace peers {

constexpr uint16_t kPort = 40211;
constexpr uint32_t kIntervalMs = 5000;  // heartbeat
constexpr uint32_t kClockValidS = 1700000000;  // a clock before this (Nov 2023) is not set
constexpr uint32_t kForgetMs = 20000;   // silent this long: gone
constexpr size_t kMaxPeers = 32;

struct Info {
  std::string id;    // built-in name (aethernode-xxxx): never changes
  std::string name;  // the name it's been given
  std::string ip;    // where the heartbeat came from
  std::string fw;    // "0.12.0 Alpha"
  std::string board;
  std::string mode;  // wifi, ethernet, ap
  int rssi = 0;      // Wi-Fi signal (dBm); 0 on Ethernet
  uint32_t uptimeS = 0;
  uint16_t lights = 0;
  bool trial = false;  // running new firmware on trial
  // Health: free memory and the lowest since boot (KB), why it last restarted, crashes so far
  uint16_t heapKB = 0, heapMinKB = 0;
  std::string restart;  // "power on", "crash", "stuck (watchdog)", "power dip", "restart", ...
  uint16_t crashes = 0;
  // Its clock (Unix seconds) when it sent this; 0 = not set. A member with no clock of its own
  // takes the cluster's (clusterClock), so a leader taking over can still run the schedule (A-76).
  uint32_t clockS = 0;
  std::string cluster;  // the cluster it belongs to ("" = none)
  uint32_t lastSeenMs = 0;
  // Heartbeats with this ID are coming from a second address too (heartbeats aren't signed, so
  // one of them may not be the node). The first address is kept; nothing secret is sent to it.
  bool clash = false;
  uint32_t otherMs = 0;  // when the other address was last heard (0 = never)
  bool sameCluster = false;  // signed with our cluster's key
};

// The first 8 bytes of the MAC of `text` (the firmware's: HMAC-SHA256 with the cluster key)
using Mac = std::function<void(const char *text, size_t n, uint8_t out[8])>;

// The heartbeat for this node, signed if `mac` is given
std::string heartbeat(const Info &self, const Mac &mac = nullptr);
// Whether a heartbeat carries a good signature by `mac`
bool signedBy(const char *buf, size_t len, const Mac &mac);
// Parses a heartbeat. False if it isn't one.
bool parse(const char *buf, size_t len, Info &out);

class Table {
 public:
  // The cluster this node is in and its MAC (no name: none). Heartbeats naming it are checked.
  void setCluster(const std::string &name, Mac mac);
  // A packet from `srcIp`. Ignores anything that isn't a heartbeat, and our own (selfId).
  bool onPacket(const char *buf, size_t len, const std::string &srcIp, uint32_t now, const std::string &selfId);
  void expire(uint32_t now);
  const std::vector<Info> &nodes() const { return nodes_; }
  // The clock of a member of our cluster heard in the last two beats (signed: only it could have
  // sent it), moved on by the time since; 0 if none has one
  uint32_t clusterClock(uint32_t now) const;

 private:
  std::vector<Info> nodes_;
  std::string cluster_;
  Mac mac_;
};

}  // namespace peers
}  // namespace aether
