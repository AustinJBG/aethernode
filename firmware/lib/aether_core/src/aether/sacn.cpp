// Written from ANSI E1.31-2018 (packet layout tables in section 4).
#include "sacn.h"

#include <cstring>

namespace aether {
namespace sacn {

static uint16_t be16(const uint8_t *p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }
static uint32_t be32(const uint8_t *p) {
  return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) | p[3];
}

static const uint8_t kAcnId[12] = {'A', 'S', 'C', '-', 'E', '1', '.', '1', '7', 0, 0, 0};

ParseResult parse(const uint8_t *buf, size_t len, DataPacket &out) {
  if (len < 126) return ParseResult::TooShort;
  // Root layer
  if (be16(buf) != 0x0010 || be16(buf + 2) != 0x0000 || memcmp(buf + 4, kAcnId, 12) != 0)
    return ParseResult::NotE131;
  if (be32(buf + 18) != 0x00000004) return ParseResult::NotData;  // sync and discovery use other vectors
  const uint16_t rootLen = be16(buf + 16) & 0x0fff;
  if (rootLen + 16u > len) return ParseResult::BadLayer;

  // Framing layer
  if (be32(buf + 40) != 0x00000002) return ParseResult::BadLayer;
  memcpy(out.cid, buf + 22, 16);
  memcpy(out.sourceName, buf + 44, 64);
  out.sourceName[64] = '\0';
  out.priority = buf[108] > 200 ? 200 : buf[108];
  out.sequence = buf[111];
  out.preview = (buf[112] & 0x80) != 0;
  out.streamTerminated = (buf[112] & 0x40) != 0;
  out.universe = be16(buf + 113);
  if (out.universe == 0 || out.universe > 63999) return ParseResult::BadUniverse;

  // DMP layer
  if (buf[117] != 0x02 || buf[118] != 0xa1 || be16(buf + 119) != 0x0000 || be16(buf + 121) != 0x0001)
    return ParseResult::BadLayer;
  const uint16_t count = be16(buf + 123);  // start code + slots
  if (count < 1 || count > 513 || 125u + count > len) return ParseResult::BadLayer;
  out.startCode = buf[125];
  out.data = buf + 126;
  out.slotCount = static_cast<uint16_t>(count - 1);
  return ParseResult::Ok;
}

bool sequenceAccepted(uint8_t last, uint8_t seq) {
  const int8_t diff = static_cast<int8_t>(static_cast<uint8_t>(seq - last));
  return !(diff <= 0 && diff > -20);
}

static void put16(uint8_t *p, uint16_t v) {
  p[0] = static_cast<uint8_t>(v >> 8);
  p[1] = static_cast<uint8_t>(v);
}
static void put32(uint8_t *p, uint32_t v) {
  put16(p, static_cast<uint16_t>(v >> 16));
  put16(p + 2, static_cast<uint16_t>(v));
}

size_t buildData(uint8_t *out, size_t cap, const uint8_t cid[16], const char *sourceName, uint8_t priority,
                 uint16_t universe, uint8_t sequence, const uint8_t *slots, uint16_t slotCount) {
  if (slotCount < 1 || slotCount > 512 || universe < 1 || universe > 63999) return 0;
  const size_t len = 126u + slotCount;
  if (cap < len) return 0;
  memset(out, 0, 126);
  // Root layer
  put16(out, 0x0010);
  put16(out + 2, 0x0000);
  memcpy(out + 4, kAcnId, 12);
  put16(out + 16, static_cast<uint16_t>(0x7000 | (len - 16)));
  put32(out + 18, 0x00000004);
  memcpy(out + 22, cid, 16);
  // Framing layer
  put16(out + 38, static_cast<uint16_t>(0x7000 | (len - 38)));
  put32(out + 40, 0x00000002);
  if (sourceName) strncpy(reinterpret_cast<char *>(out + 44), sourceName, 63);
  out[108] = priority > 200 ? 200 : priority;
  put16(out + 109, 0);  // sync address: none
  out[111] = sequence;
  out[112] = 0;  // options
  put16(out + 113, universe);
  // DMP layer
  put16(out + 115, static_cast<uint16_t>(0x7000 | (len - 115)));
  out[117] = 0x02;
  out[118] = 0xa1;
  put16(out + 119, 0x0000);
  put16(out + 121, 0x0001);
  put16(out + 123, static_cast<uint16_t>(slotCount + 1));
  out[125] = kStartCodeDmx;
  memcpy(out + 126, slots, slotCount);
  return len;
}

void multicastAddress(uint16_t universe, uint8_t out[4]) {
  out[0] = 239;
  out[1] = 255;
  out[2] = static_cast<uint8_t>(universe >> 8);
  out[3] = static_cast<uint8_t>(universe & 0xff);
}

}  // namespace sacn
}  // namespace aether
