// Which board a firmware image is built for. Since 0.21.0 every image carries the text
// "AETHER-BOARD:<board>;" (main.cpp), and an upload is searched for it as it arrives: an image
// for the other board is refused before it's installed. (One for the esp32dev installed on a
// WT32-ETH01 never started Ethernet and took the node off the network: A-54.) An image with no
// marker, from before 0.21.0, is still taken, so going back to an older version keeps working.
// Pure C++.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace aether {
namespace board_marker {

class Finder {
 public:
  // The next piece of the image, in order. A marker split across pieces is found.
  void feed(const uint8_t *p, size_t n);
  bool found() const { return found_; }
  const std::string &board() const { return board_; }  // the first marker's board ("" = none yet)
  // Found, and for a board other than `ours`
  bool otherBoard(const char *ours) const { return found_ && board_ != ours; }

 private:
  void restart(char c);
  size_t matched_ = 0;  // characters of the prefix matched so far
  bool inName_ = false, found_ = false;
  std::string name_, board_;
};

}  // namespace board_marker
}  // namespace aether
