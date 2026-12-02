#include "board_marker.h"

namespace aether {
namespace board_marker {

namespace {
// The prefix "AETHER-BOARD:", each character with bit 5 flipped, so it isn't in the image as it
// is: the only copy there is the marker. (Kept as it is, the compiler put it straight before other
// text, which a ';' could have made look like a marker for some other board.)
constexpr char kFlip = 0x20;
const char kCoded[] = {'a', 'e', 't', 'h', 'e', 'r', '-' ^ kFlip, 'b', 'o', 'a', 'r', 'd', ':' ^ kFlip};
constexpr size_t kPrefixLen = sizeof(kCoded);
inline char prefixAt(size_t i) { return static_cast<char>(kCoded[i] ^ kFlip); }
// Where a match falls back to on a wrong character (the prefix's own repeats: "...BOA" ends in
// the "A" it starts with)
const uint8_t kFail[kPrefixLen] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0};
constexpr size_t kMaxName = 24;
}  // namespace

void Finder::restart(char c) {
  inName_ = false;
  name_.clear();
  matched_ = c == prefixAt(0) ? 1 : 0;  // (a board name holds no 'A': nothing else to fall back to)
}

void Finder::feed(const uint8_t *p, size_t n) {
  for (size_t i = 0; i < n && !found_; i++) {
    const char c = static_cast<char>(p[i]);
    if (!inName_) {
      while (matched_ && c != prefixAt(matched_)) matched_ = kFail[matched_ - 1];
      if (c == prefixAt(matched_) && ++matched_ == kPrefixLen) inName_ = true, name_.clear();
      continue;
    }
    if (c == ';' && !name_.empty()) {
      found_ = true;
      board_ = name_;
    } else if (((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-') && name_.size() < kMaxName) {
      name_ += c;
    } else {
      restart(c);
    }
  }
}

}  // namespace board_marker
}  // namespace aether
