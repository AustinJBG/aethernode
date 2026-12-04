// The cluster link over the network (0.36.0). Pure C++: the socket is in src/cluster_link.cpp.
//
// ESP-NOW only reaches members on the same Wi-Fi channel and within radio range. On a network
// with many access points (a campus), members join different access points on different channels
// and never hear each other, so each one leads on its own. So every cluster frame also goes over
// UDP: broadcast on the network, and to each member whose address is known (its Hello, the frames
// it sent us over the network, and the clusterPeers setting). The frames are the same sealed
// frames ESP-NOW carries; in front goes the sender's 6-byte MAC, the ID each frame is sealed and
// checked under (ESP-NOW gives it with the frame; UDP doesn't). A frame that arrives both ways is
// taken once.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace aether {
namespace cluster_net {

constexpr uint16_t kPort = 5570;
constexpr uint8_t kMagic0 = 'a', kMagic1 = 'N';
constexpr size_t kPrefix = 2 + 6;  // magic, sender MAC
constexpr size_t kMaxPeers = 8;    // addresses learned from frames
constexpr uint32_t kPeerMs = 60000;  // a learned address is dropped after this long unheard

// The UDP packet for a frame: magic, the sender's MAC, the frame. Returns its length (out holds
// kPrefix + n bytes).
size_t wrap(const uint8_t mac[6], const uint8_t *frame, size_t n, uint8_t *out);
// The sender's MAC and the frame in a packet; false if it isn't one of ours (or too short/long).
bool unwrap(const uint8_t *pkt, size_t n, size_t maxFrame, const uint8_t *&mac, const uint8_t *&frame, size_t &frameLen);

// "10.0.0.5, 10.0.0.6" -> IPv4 addresses, first octet in the top byte. False (and nothing) if any
// part isn't an address. Empty text = no addresses.
bool parsePeers(const std::string &text, std::vector<uint32_t> &out);

// Remembers the last frames taken (sender and counter) so the copy that comes the other way is
// dropped. A sender's counter goes up with every frame it sends, so the pair names one frame.
class Dedupe {
 public:
  // True if this frame was seen already; otherwise remembers it and returns false
  bool seen(uint64_t sender, uint32_t counter, uint8_t type);

 private:
  struct Entry {
    uint64_t sender = 0;
    uint32_t counter = 0;
    uint8_t type = 0;
    bool used = false;
  };
  static constexpr size_t kSize = 48;
  Entry e_[kSize];
  size_t next_ = 0;
};

// The addresses learned from frames that came over the network
class Peers {
 public:
  void heard(uint32_t ip, uint32_t nowMs);
  // The ones heard in the last kPeerMs
  std::vector<uint32_t> live(uint32_t nowMs) const;

 private:
  struct Peer {
    uint32_t ip;
    uint32_t atMs;
  };
  std::vector<Peer> p_;
};

}  // namespace cluster_net
}  // namespace aether
