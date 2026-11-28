// Art-Net 4 parsing (ArtDmx, ArtPoll) and the ArtPollReply that lets consoles discover the node.
// Pure C++. Written from the Art-Net 4 specification (Artistic Licence).
#pragma once

#include <cstddef>
#include <cstdint>

namespace aether {
namespace artnet {

constexpr uint16_t kPort = 6454;
constexpr uint16_t kOpPoll = 0x2000;
constexpr uint16_t kOpPollReply = 0x2100;
constexpr uint16_t kOpDmx = 0x5000;
constexpr size_t kPollReplySize = 239;

// Returns the OpCode of an Art-Net packet, or 0 if it isn't one.
uint16_t opcode(const uint8_t *buf, size_t len);

struct DmxPacket {
  uint16_t portAddress;  // 15-bit: Net (7 bits) << 8 | Sub-Net << 4 | Universe
  uint8_t sequence;      // 0 = sequencing off
  const uint8_t *data;   // points into the packet buffer
  uint16_t length;       // 2-512
};

bool parseDmx(const uint8_t *buf, size_t len, DmxPacket &out);

struct NodeInfo {
  uint8_t ip[4];
  uint8_t mac[6];
  const char *shortName;  // up to 17 characters
  const char *longName;   // up to 63
  const char *report;     // node report text, up to 63
  uint16_t portAddress;   // the universe we output
  uint16_t firmwareVersion;
  bool dhcp;
};

// Builds a 239-byte ArtPollReply. Returns its size.
size_t buildPollReply(const NodeInfo &info, uint8_t out[kPollReplySize]);

// Builds an ArtDmx packet for a 15-bit port-address. `length` is rounded up to an even 2-512
// (padding with 0). `out` needs 18 + 512 bytes at most; returns the length written, or 0.
size_t buildDmx(uint8_t *out, size_t cap, uint8_t sequence, uint16_t portAddress, const uint8_t *slots, uint16_t length);

// sACN universes are numbered from 1; Art-Net port-addresses from 0. We map universe N <-> N-1
// unless configured otherwise (Onyx follows the same convention).
inline uint16_t sacnUniverseFromPortAddress(uint16_t pa) { return static_cast<uint16_t>(pa + 1); }

}  // namespace artnet
}  // namespace aether
