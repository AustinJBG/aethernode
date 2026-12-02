#include "peers.h"

#include "access.h"

#include <ArduinoJson.h>

#include <algorithm>
#include <cstring>

namespace aether {
namespace peers {

namespace {
const char kSigField[] = ",\"sig\":\"";            // then 16 hex digits and "}
constexpr size_t kSigTail = sizeof(kSigField) - 1 + 16 + 2;
const char kHex[] = "0123456789abcdef";
}  // namespace

bool signedBy(const char *buf, size_t len, const Mac &mac) {
  if (!mac || len < kSigTail + 2 || memcmp(buf + len - kSigTail, kSigField, sizeof(kSigField) - 1) != 0 ||
      memcmp(buf + len - 2, "\"}", 2) != 0)
    return false;
  std::string text(buf, len - kSigTail);
  text += '}';
  uint8_t m[8];
  mac(text.data(), text.size(), m);
  const char *s = buf + len - 18;
  uint8_t diff = 0;  // every digit compared, whatever the first wrong one (no timing to learn from)
  for (int i = 0; i < 8; i++) diff |= (s[2 * i] ^ kHex[m[i] >> 4]) | (s[2 * i + 1] ^ kHex[m[i] & 15]);
  return diff == 0;
}

std::string heartbeat(const Info &s, const Mac &mac) {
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
  if (s.clockS) d["clock"] = s.clockS;
  std::string out;
  serializeJson(d, out);
  if (mac && out.size() >= 2 && out.back() == '}') {
    uint8_t m[8];
    mac(out.data(), out.size(), m);
    out.pop_back();
    out += kSigField;
    for (uint8_t b : m) out += kHex[b >> 4], out += kHex[b & 15];
    out += "\"}";
  }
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
  o.clockS = d["clock"].is<uint32_t>() ? d["clock"].as<uint32_t>() : 0;
  if (o.clockS < kClockValidS) o.clockS = 0;
  return true;
}

uint32_t Table::clusterClock(uint32_t now) const {
  for (const Info &n : nodes_)
    if (n.sameCluster && n.clockS && now - n.lastSeenMs < 2 * kIntervalMs) return n.clockS + (now - n.lastSeenMs) / 1000;
  return 0;
}

void Table::setCluster(const std::string &name, Mac mac) {
  // As a heartbeat's cluster name is read (parse): a name with a quote or an & in it would
  // otherwise never match, and its members' heartbeats would never count as signed
  cluster_ = access::plainText(name);
  mac_ = cluster_.empty() ? nullptr : std::move(mac);
}

bool Table::onPacket(const char *buf, size_t len, const std::string &srcIp, uint32_t now, const std::string &selfId) {
  Info i;
  if (!parse(buf, len, i) || i.id == selfId) return false;
  i.ip = srcIp;
  i.lastSeenMs = now;
  i.sameCluster = !cluster_.empty() && i.cluster == cluster_ && signedBy(buf, len, mac_);
  for (Info &n : nodes_)
    if (n.id == i.id) {
      const bool live = now - n.lastSeenMs < 2 * kIntervalMs;
      if (n.sameCluster && !i.sameCluster && live) {
        // A member of our cluster, signed, and this isn't: not the node (or the node has just
        // left the cluster, and is taken once its signed beats stop)
        n.otherMs = now ? now : 1;
        n.clash = true;
        return false;
      }
      if (i.sameCluster && !n.sameCluster) {
        // Signed by our cluster: it's the node, wherever it is; the address we had may not have been
        n = i;
        return true;
      }
      if (n.ip != srcIp) {
        // Another address is using this ID. If the one we know has gone quiet, the node has moved
        // (a new DHCP lease) and the new address is taken. While the known one may still be
        // there, the newcomer is noted and left out.
        if (live) {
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
  if (nodes_.size() >= kMaxPeers) {
    // Full: the unsigned row heard longest ago makes room (our cluster's members stay)
    auto out = nodes_.end();
    for (auto it = nodes_.begin(); it != nodes_.end(); ++it)
      if (!it->sameCluster && (out == nodes_.end() || now - it->lastSeenMs > now - out->lastSeenMs)) out = it;
    if (out == nodes_.end()) return false;
    nodes_.erase(out);
  }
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
