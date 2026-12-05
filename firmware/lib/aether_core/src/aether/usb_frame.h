// The node's page over the USB cable: the lines a laptop and a node trade on the serial port to
// carry the page's connections (scripts/usb-page.py on the laptop, src/usb_link.cpp on the node).
//
// A frame is one line: the mark (0x1E, which nothing typed or logged contains), then
//   <kind><channel> <data in base64> <CRC-16 in 4 hex digits>
// The CRC covers the kind, the channel number and the data, so a frame that a log line from
// another part of the firmware landed in the middle of is refused, not passed on garbled.
//
// Laptop to node: 'O' open a connection to the node's own port (the data is "80" or "81"),
// 'D' bytes for it, 'C' close it, 'P' "still here" (with no word from the laptop for a while,
// the node closes every connection; the first one a script sends says "new", and the node
// closes what an earlier run left open), 'B' a faster serial speed (the data is the baud rate).
// Node to laptop: 'o' opened, 'f' couldn't open, 'd' bytes from the node, 'a' how many of the
// laptop's bytes went in (the data is the count; the laptop has at most kWindow unacknowledged),
// 'c' closed, 'p' the answer to 'P' (the data is the node's name), 'b' the answer to 'B', sent
// at the old speed just before the node switches (once the laptop goes quiet, back to 115200).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace aether {
namespace usb_frame {

constexpr char kMark = '\x1e';
constexpr size_t kMaxData = 180;   // bytes in one 'D' or 'd' frame
constexpr size_t kMaxLine = 400;   // the longest frame line, mark and line end included
constexpr size_t kWindow = 640;    // bytes the laptop may send ahead of the node's 'a' (fits its 1 KB serial buffer)

struct Frame {
  char kind = 0;
  uint8_t channel = 0;
  std::string data;
};

uint16_t crc16(const uint8_t *p, size_t n, uint16_t crc = 0xFFFF);  // CRC-16/CCITT-FALSE
std::string base64(const uint8_t *p, size_t n);
bool unbase64(const std::string &in, std::string &out);  // false if it isn't base64

// A whole frame line: a line break first (so it starts its own line after anything logged),
// the mark, the frame and its line end
std::string make(char kind, uint8_t channel, const uint8_t *data, size_t n);
inline std::string make(char kind, uint8_t channel, const std::string &data = std::string()) {
  return make(kind, channel, reinterpret_cast<const uint8_t *>(data.data()), data.size());
}
// The text of a line from its mark on, without the mark or its line end; false if it isn't a
// whole, correct frame
bool parse(const std::string &text, Frame &out);

}  // namespace usb_frame
}  // namespace aether
