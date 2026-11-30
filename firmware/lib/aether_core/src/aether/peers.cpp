#include "peers.h"

#include "access.h"

#include <ArduinoJson.h>

#include <algorithm>

namespace aether {
namespace peers {

std::string heartbeat(const Info &s) {
  JsonDocument d;
  d["aethernode"] = 1;  // marks a heartbeat (and its format)
  d["id"] = s.id;
  d["name"] = s.name;
  d["fw"] = s.fw;
  d["board"] = s.board;
  d["mode"] = s.mode;
  d["rssi"] = s.rssi;
  d["up"] = s.uptimeS;
  d["lights"] = s.lights;
  if (s.trial) d["trial"] = true;
  if (!s.cluster.empty()) d["cluster"] = s.cluster;
  if (s.heapKB) d["heap"] = s.heapKB, d["heapMin"] = s.heapMinKB;
  if (!s.restart.empty()) d["restart"] = s.restart;
  if (s.crashes) d["crashes"] = s.crashes;
  std::string out;
  serializeJson(d, out);
  return out;
}

bool parse(const char *buf, size_t len, Info &o) {
  if (len < 2 || len > 512 || buf[0] != '{') return false;
  JsonDocument d;
  if (deserializeJson(d, buf, len) != DeserializationError::Ok) return false;
  if (d["aethernode"].as<int>() != 1 || !d["id"].is<const char *>()) return false;
  auto str = [&](const char *k, size_t max) {
    std::string v = d[k].is<const char *>() ? d[k].as<const char *>() : "";
    return v.substr(0, max);
  };
  // Anyone on the network can send one of these: only what a node could have sent is kept
  o.id = str("id", 32);
  if (o.id.empty() || o.id != access::hostText(o.id)) return false;
  o.name = access::hostText(str("name", 32));
  o.fw = access::plainText(str("fw", 32));
  o.board = access::plainText(str("board", 24));
  o.mode = access::plainText(str("mode", 12));
  o.rssi = d["rssi"].is<int>() ? d["rssi"].as<int>() : 0;
  o.uptimeS = d["up"].is<unsigned long>() ? d["up"].as<unsigned long>() : 0;
  o.lights = d["lights"].is<unsigned>() ? static_cast<uint16_t>(std::min(d["lights"].as<unsigned>(), 255u)) : 0;
  o.cluster = access::plainText(d["cluster"] | "");
  o.trial = d["trial"].is<bool>() && d["trial"].as<bool>();
  auto u16 = [&](const char *k) { return d[k].is<unsigned>() ? static_cast<uint16_t>(std::min(d[k].as<unsigned>(), 65535u)) : 0; };
  o.heapKB = u16("heap");
  o.heapMinKB = u16("heapMin");
  o.crashes = u16("crashes");
  o.restart = access::plainText(str("restart", 24), 24);
  return true;
}

bool Table::onPacket(const char *buf, size_t len, const std::string &srcIp, uint32_t now, const std::string &selfId) {
  Info i;
  if (!parse(buf, len, i) || i.id == selfId) return false;
  i.ip = srcIp;
  i.lastSeenMs = now;
  for (Info &n : nodes_)
    if (n.id == i.id) {
      if (n.ip != srcIp) {
        // Another address is using this ID. If the one we know has gone quiet, the node has moved
        // (a new DHCP lease) and the new address is taken. While the known one may still be
        // there, the newcomer is noted and left out.
        if (now - n.lastSeenMs < 2 * kIntervalMs) {
          n.otherMs = now ? now : 1;
          return false;
        }
      } else {
        // The known address, still sending. If the other one was heard lately, both are live:
        // two devices are announcing themselves as this node.
        i.otherMs = n.otherMs;
        i.clash = n.otherMs && now - n.otherMs < 4 * kIntervalMs;
      }
      n = i;
      return true;
    }
  if (nodes_.size() >= kMaxPeers) return false;
  nodes_.push_back(i);
  std::sort(nodes_.begin(), nodes_.end(), [](const Info &a, const Info &b) { return a.name < b.name; });
  return true;
}

void Table::expire(uint32_t now) {
  nodes_.erase(std::remove_if(nodes_.begin(), nodes_.end(), [&](const Info &n) { return now - n.lastSeenMs > kForgetMs; }),
               nodes_.end());
}

}  // namespace peers
}  // namespace aether
