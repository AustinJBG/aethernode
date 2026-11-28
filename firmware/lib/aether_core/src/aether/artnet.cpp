#include "artnet.h"

#include <cstring>

namespace aether {
namespace artnet {

static const uint8_t kId[8] = {'A', 'r', 't', '-', 'N', 'e', 't', 0};

uint16_t opcode(const uint8_t *buf, size_t len) {
  if (len < 10 || memcmp(buf, kId, 8) != 0) return 0;
  return static_cast<uint16_t>(buf[8] | (buf[9] << 8));  // little-endian
}

bool parseDmx(const uint8_t *buf, size_t len, DmxPacket &out) {
  if (opcode(buf, len) != kOpDmx || len < 20) return false;
  const uint16_t protVer = static_cast<uint16_t>((buf[10] << 8) | buf[11]);
  if (protVer < 14) return false;
  out.sequence = buf[12];
  out.portAddress = static_cast<uint16_t>(((buf[15] & 0x7f) << 8) | buf[14]);
  const uint16_t length = static_cast<uint16_t>((buf[16] << 8) | buf[17]);
  if (length < 2 || length > 512 || 18u + length > len) return false;
  out.data = buf + 18;
  out.length = length;
  return true;
}

static void putString(uint8_t *dst, size_t size, const char *s) {
  memset(dst, 0, size);
  if (!s) return;
  const size_t n = strnlen(s, size - 1);
  memcpy(dst, s, n);
}

size_t buildDmx(uint8_t *out, size_t cap, uint8_t sequence, uint16_t portAddress, const uint8_t *slots, uint16_t length) {
  if (length < 1 || length > 512 || portAddress > 0x7fff) return 0;
  const uint16_t n = static_cast<uint16_t>((length + 1) & ~1u) < 2 ? 2 : static_cast<uint16_t>((length + 1) & ~1u);
  if (cap < 18u + n) return 0;
  memcpy(out, kId, 8);
  out[8] = kOpDmx & 0xff;
  out[9] = kOpDmx >> 8;
  out[10] = 0;
  out[11] = 14;  // protocol version
  out[12] = sequence;
  out[13] = 0;  // physical port
  out[14] = static_cast<uint8_t>(portAddress & 0xff);
  out[15] = static_cast<uint8_t>(portAddress >> 8);
  out[16] = static_cast<uint8_t>(n >> 8);
  out[17] = static_cast<uint8_t>(n & 0xff);
  memcpy(out + 18, slots, length);
  if (n > length) memset(out + 18 + length, 0, n - length);
  return 18u + n;
}

size_t buildPollReply(const NodeInfo &info, uint8_t out[kPollReplySize]) {
  memset(out, 0, kPollReplySize);
  memcpy(out, kId, 8);
  out[8] = kOpPollReply & 0xff;
  out[9] = kOpPollReply >> 8;
  memcpy(out + 10, info.ip, 4);
  out[14] = kPort & 0xff;  // port, little-endian
  out[15] = kPort >> 8;
  out[16] = static_cast<uint8_t>(info.firmwareVersion >> 8);
  out[17] = static_cast<uint8_t>(info.firmwareVersion & 0xff);
  out[18] = static_cast<uint8_t>((info.portAddress >> 8) & 0x7f);  // Net
  out[19] = static_cast<uint8_t>((info.portAddress >> 4) & 0x0f);  // Sub-Net
  out[20] = 0x00;  // OEM code: unregistered (placeholder until we have one)
  out[21] = 0xff;
  out[23] = 0xe0;  // Status1: indicators normal (11), port-address set by network/web (10)
  putString(out + 26, 18, info.shortName);
  putString(out + 44, 64, info.longName);
  putString(out + 108, 64, info.report);
  out[173] = 1;     // one port
  out[174] = 0x80;  // port 0 outputs DMX512-style data from the network
  out[182] = 0x80;  // GoodOutputA: data being output
  out[190] = static_cast<uint8_t>(info.portAddress & 0x0f);  // SwOut
  out[200] = 0x00;  // Style: StNode
  memcpy(out + 201, info.mac, 6);
  memcpy(out + 207, info.ip, 4);  // BindIp
  out[211] = 1;                   // BindIndex
  out[212] = static_cast<uint8_t>(0x08 | 0x04 | (info.dhcp ? 0x02 : 0x00));  // 15-bit, DHCP capable, DHCP on
  return kPollReplySize;
}

}  // namespace artnet
}  // namespace aether
