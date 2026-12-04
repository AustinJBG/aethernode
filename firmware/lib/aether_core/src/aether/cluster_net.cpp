#include "cluster_net.h"

#include <cstring>

namespace aether {
namespace cluster_net {

size_t wrap(const uint8_t mac[6], const uint8_t *frame, size_t n, uint8_t *out) {
  out[0] = kMagic0;
  out[1] = kMagic1;
  memcpy(out + 2, mac, 6);
  memcpy(out + kPrefix, frame, n);
  return kPrefix + n;
}

bool unwrap(const uint8_t *pkt, size_t n, size_t maxFrame, const uint8_t *&mac, const uint8_t *&frame, size_t &frameLen) {
  if (n < kPrefix + 4 || n > kPrefix + maxFrame || pkt[0] != kMagic0 || pkt[1] != kMagic1) return false;
  mac = pkt + 2;
  frame = pkt + kPrefix;
  frameLen = n - kPrefix;
  return true;
}

static bool parseIp(const std::string &s, uint32_t &ip) {
  uint32_t v = 0;
  int parts = 0;
  size_t i = 0;
  while (parts < 4) {
    if (i >= s.size() || s[i] < '0' || s[i] > '9') return false;
    uint32_t octet = 0;
    size_t digits = 0;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
      octet = octet * 10 + static_cast<uint32_t>(s[i] - '0');
      if (++digits > 3 || octet > 255) return false;
      i++;
    }
    v = (v << 8) | octet;
    parts++;
    if (parts < 4) {
      if (i >= s.size() || s[i] != '.') return false;
      i++;
    }
  }
  if (i != s.size() || v == 0) return false;
  ip = v;
  return true;
}

bool parsePeers(const std::string &text, std::vector<uint32_t> &out) {
  std::vector<uint32_t> got;
  std::string cur;
  for (size_t i = 0; i <= text.size(); i++) {
    const char c = i < text.size() ? text[i] : ',';
    if (c == ',' || c == ' ' || c == ';') {
      if (!cur.empty()) {
        uint32_t ip;
        if (!parseIp(cur, ip)) return false;
        bool dup = false;
        for (uint32_t g : got) dup = dup || g == ip;
        if (!dup) got.push_back(ip);
        cur.clear();
      }
    } else {
      cur += c;
    }
  }
  out = got;
  return true;
}

bool Dedupe::seen(uint64_t sender, uint32_t counter, uint8_t type) {
  for (const Entry &x : e_)
    if (x.used && x.sender == sender && x.counter == counter && x.type == type) return true;
  e_[next_] = {sender, counter, type, true};
  next_ = (next_ + 1) % kSize;
  return false;
}

void Peers::heard(uint32_t ip, uint32_t nowMs) {
  for (Peer &p : p_)
    if (p.ip == ip) {
      p.atMs = nowMs;
      return;
    }
  if (p_.size() >= kMaxPeers) {
    size_t oldest = 0;
    for (size_t i = 1; i < p_.size(); i++)
      if (nowMs - p_[i].atMs > nowMs - p_[oldest].atMs) oldest = i;
    p_.erase(p_.begin() + static_cast<long>(oldest));
  }
  p_.push_back({ip, nowMs});
}

std::vector<uint32_t> Peers::live(uint32_t nowMs) const {
  std::vector<uint32_t> out;
  for (const Peer &p : p_)
    if (nowMs - p.atMs < kPeerMs) out.push_back(p.ip);
  return out;
}

}  // namespace cluster_net
}  // namespace aether
