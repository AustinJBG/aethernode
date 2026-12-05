#include "aether/usb_frame.h"

#include <cstdio>

namespace aether {
namespace usb_frame {
namespace {

const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int b64Value(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

int hexValue(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

uint16_t frameCrc(char kind, uint8_t channel, const std::string &data) {
  const uint8_t head[2] = {static_cast<uint8_t>(kind), channel};
  return crc16(reinterpret_cast<const uint8_t *>(data.data()), data.size(), crc16(head, 2));
}

}  // namespace

uint16_t crc16(const uint8_t *p, size_t n, uint16_t crc) {
  for (size_t i = 0; i < n; i++) {
    crc ^= static_cast<uint16_t>(p[i] << 8);
    for (int b = 0; b < 8; b++) crc = (crc & 0x8000) ? static_cast<uint16_t>((crc << 1) ^ 0x1021) : static_cast<uint16_t>(crc << 1);
  }
  return crc;
}

std::string base64(const uint8_t *p, size_t n) {
  std::string out;
  out.reserve((n + 2) / 3 * 4);
  for (size_t i = 0; i < n; i += 3) {
    const uint32_t v = (static_cast<uint32_t>(p[i]) << 16) | (i + 1 < n ? static_cast<uint32_t>(p[i + 1]) << 8 : 0) |
                       (i + 2 < n ? p[i + 2] : 0);
    out += kB64[(v >> 18) & 63];
    out += kB64[(v >> 12) & 63];
    out += i + 1 < n ? kB64[(v >> 6) & 63] : '=';
    out += i + 2 < n ? kB64[v & 63] : '=';
  }
  return out;
}

bool unbase64(const std::string &in, std::string &out) {
  out.clear();
  if (in.size() % 4) return false;
  for (size_t i = 0; i < in.size(); i += 4) {
    int v[4];
    int pad = 0;
    for (int k = 0; k < 4; k++) {
      const char c = in[i + k];
      if (c == '=') {
        // padding only at the very end, and only in the last two places
        if (i + 4 != in.size() || k < 2) return false;
        v[k] = 0;
        pad++;
      } else {
        if (pad) return false;
        v[k] = b64Value(c);
        if (v[k] < 0) return false;
      }
    }
    const uint32_t w = (static_cast<uint32_t>(v[0]) << 18) | (static_cast<uint32_t>(v[1]) << 12) |
                       (static_cast<uint32_t>(v[2]) << 6) | static_cast<uint32_t>(v[3]);
    out += static_cast<char>((w >> 16) & 0xFF);
    if (pad < 2) out += static_cast<char>((w >> 8) & 0xFF);
    if (pad < 1) out += static_cast<char>(w & 0xFF);
  }
  return true;
}

std::string make(char kind, uint8_t channel, const uint8_t *data, size_t n) {
  std::string out = "\n";
  out += kMark;
  out += kind;
  out += std::to_string(channel);
  out += ' ';
  out += base64(data, n);
  const uint8_t head[2] = {static_cast<uint8_t>(kind), channel};
  char crc[8];
  snprintf(crc, sizeof(crc), " %04x\n", static_cast<unsigned>(crc16(data, n, crc16(head, 2))));
  out += crc;
  return out;
}

bool parse(const std::string &text, Frame &out) {
  // <kind><channel> <base64> <crc>
  if (text.size() < 8 || text.size() > kMaxLine) return false;
  const char kind = text[0];
  if (!((kind >= 'a' && kind <= 'z') || (kind >= 'A' && kind <= 'Z'))) return false;
  size_t i = 1;
  unsigned channel = 0;
  const size_t digits = i;
  while (i < text.size() && text[i] >= '0' && text[i] <= '9' && i - digits < 3) channel = channel * 10 + static_cast<unsigned>(text[i++] - '0');
  if (i == digits || channel > 255 || i >= text.size() || text[i] != ' ') return false;
  const size_t sp = text.find(' ', i + 1);
  if (sp == std::string::npos || text.size() - sp != 5) return false;
  uint16_t crc = 0;
  for (size_t k = sp + 1; k < text.size(); k++) {
    const int h = hexValue(text[k]);
    if (h < 0) return false;
    crc = static_cast<uint16_t>((crc << 4) | static_cast<uint16_t>(h));
  }
  std::string data;
  if (!unbase64(text.substr(i + 1, sp - i - 1), data)) return false;
  if (data.size() > kMaxData) return false;
  if (frameCrc(kind, static_cast<uint8_t>(channel), data) != crc) return false;
  out.kind = kind;
  out.channel = static_cast<uint8_t>(channel);
  out.data.swap(data);
  return true;
}

}  // namespace usb_frame
}  // namespace aether
