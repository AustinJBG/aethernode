// Other AetherNodes on the network. Pure C++.
//
// Every node broadcasts a small heartbeat (JSON over UDP, port kPort) every few seconds with what
// the Nodes list shows: names, firmware, board, signal, uptime, lights. Each node keeps the ones
// it hears in a PeerTable and forgets a node that goes quiet. Nothing in it is secret.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace aether {
namespace peers {

constexpr uint16_t kPort = 40211;
constexpr uint32_t kIntervalMs = 5000;  // heartbeat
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
  std::string cluster;  // the cluster it belongs to ("" = none)
  uint32_t lastSeenMs = 0;
  // Heartbeats with this ID are coming from a second address too (heartbeats aren't signed, so
  // one of them may not be the node). The first address is kept; nothing secret is sent to it.
  bool clash = false;
  uint32_t otherMs = 0;  // when the other address was last heard (0 = never)
};

// The heartbeat for this node
std::string heartbeat(const Info &self);
// Parses a heartbeat. False if it isn't one.
bool parse(const char *buf, size_t len, Info &out);

class Table {
 public:
  // A packet from `srcIp`. Ignores anything that isn't a heartbeat, and our own (selfId).
  bool onPacket(const char *buf, size_t len, const std::string &srcIp, uint32_t now, const std::string &selfId);
  void expire(uint32_t now);
  const std::vector<Info> &nodes() const { return nodes_; }

 private:
  std::vector<Info> nodes_;
};

}  // namespace peers
}  // namespace aether
