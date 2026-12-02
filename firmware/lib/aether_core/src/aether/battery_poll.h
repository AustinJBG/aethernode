// Which Aputure light to ask for its battery, and when. Pure C++ (T-24: it was inline in
// main.cpp, untested, with a leftover variable; a change to it could make reads interrupt fades or
// never happen, and CI couldn't tell).
//
// Each light this node sends to is asked about once a minute, in turn. Asking takes the radio for
// up to half a second, so an ask only goes when the lights have been still for kQuietMs (nothing
// sent, no bulbs pairing) and the Aputure side is ready (keys loaded, no job running). A light that
// missed its last kMissed asks (switched off) is asked only every kMissedEvery-th round: it cost
// the whole wait every time.
#pragma once

#include <cstddef>
#include <cstdint>

namespace aether {

class BatteryPoll {
 public:
  static constexpr uint32_t kEveryMs = 60000, kQuietMs = 2000;
  static constexpr uint8_t kMissed = 3, kMissedEvery = 10;

  // Every loop. quiet: nothing on the radio now; ready: an ask could start now. light(i, misses)
  // says whether light i is one to ask (an Aputure light this node sends to) and sets its missed
  // asks. Returns the light to ask now, or -1; after an ask call asked().
  template <class Light>
  int pick(uint32_t now, bool quiet, bool ready, size_t n, Light light) {
    if (!quiet) quietSince_ = now;
    if (now - lastAsk_ < kEveryMs || !ready) return -1;
    if (now - quietSince_ < kQuietMs) return -1;
    for (size_t k = 0; k < n; k++) {
      const size_t i = (next_ + k) % n;
      uint8_t misses = 0;
      if (!light(i, misses)) continue;
      if (misses >= kMissed && rounds_ % kMissedEvery != 0) continue;
      next_ = (i + 1) % n;
      picked_ = i;
      return static_cast<int>(i);
    }
    lastAsk_ = now ? now : 1;  // none to ask: look again in a minute
    rounds_++;
    return -1;
  }
  // The ask went out (ok), or couldn't start: the same light is tried again next loop
  void asked(uint32_t now, bool ok) {
    if (!ok) {
      next_ = picked_;
      return;
    }
    lastAsk_ = now ? now : 1;
    rounds_++;
  }

 private:
  uint32_t lastAsk_ = 0, quietSince_ = 0, rounds_ = 0;
  size_t next_ = 0, picked_ = 0;
};

}  // namespace aether
