// sACN (ANSI E1.31) data packet parsing. Pure C++: the network layer hands us UDP payloads.
#pragma once

#include <cstddef>
#include <cstdint>

namespace aether {
namespace sacn {

constexpr uint16_t kPort = 5568;
constexpr uint8_t kStartCodeDmx = 0x00;
constexpr uint8_t kStartCodePerAddressPriority = 0xDD;  // per-address priority (ETC extension)

struct DataPacket {
  uint8_t cid[16];
  char sourceName[65];  // NUL-terminated
  uint8_t priority;     // 0-200
  uint8_t sequence;
  bool preview;            // options bit 7: for visualisers, not for output
  bool streamTerminated;   // options bit 6: source is leaving now
  uint16_t universe;       // 1-63999
  uint8_t startCode;
  const uint8_t *data;     // slots after the start code (points into the packet buffer)
  uint16_t slotCount;      // 0-512
};

enum class ParseResult : uint8_t { Ok, TooShort, NotE131, NotData, BadLayer, BadUniverse };

// Parses one E1.31 data packet. data points into buf, so keep buf alive while using it.
ParseResult parse(const uint8_t *buf, size_t len, DataPacket &out);

// E1.31 6.7.2: a packet whose sequence number is up to 19 behind the last one is out of order and
// must be dropped. Returns true if `seq` should be accepted given the last accepted `last`.
bool sequenceAccepted(uint8_t last, uint8_t seq);

// Multicast group for a universe: 239.255.<hi>.<lo>
void multicastAddress(uint16_t universe, uint8_t out[4]);

// Builds an E1.31 data packet (start code 0) with `slotCount` slots (1-512). `out` needs
// 126 + slotCount bytes; returns the length written, or 0 if it doesn't fit.
size_t buildData(uint8_t *out, size_t cap, const uint8_t cid[16], const char *sourceName, uint8_t priority,
                 uint16_t universe, uint8_t sequence, const uint8_t *slots, uint16_t slotCount);

}  // namespace sacn
}  // namespace aether
