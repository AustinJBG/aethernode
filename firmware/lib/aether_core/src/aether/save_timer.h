// When to write changed settings or a changed show to flash. Changes are batched (written once
// they've been quiet for a few seconds), and a write that fails is tried again after a wait, not
// on every pass of the loop: it used to be retried thousands of times a second, with nothing to
// say it was failing. Pure C++.
#pragma once

#include <cstdint>

namespace aether {

class SaveTimer {
 public:
  static constexpr uint32_t kRetry1Ms = 30000;   // after the first failure
  static constexpr uint32_t kRetryMs = 300000;   // after each one that follows

  void markDirty(uint32_t nowMs) {
    dirty_ = true;
    dirtyAt_ = nowMs;
  }
  void markClean() { dirty_ = false; }
  bool dirty() const { return dirty_; }
  // Failed saves in a row (0 = the last one worked): what the page warns about
  uint32_t failures() const { return fails_; }

  // True when a save should be tried now: there are changes, they've been quiet for `quietMs`,
  // and the wait after a failed try is over
  bool due(uint32_t nowMs, uint32_t quietMs) const {
    if (!dirty_ || nowMs - dirtyAt_ < quietMs) return false;
    return !fails_ || nowMs - failAt_ >= (fails_ == 1 ? kRetry1Ms : kRetryMs);
  }
  // What a save came to (whoever asked for it)
  void saved() {
    dirty_ = false;
    fails_ = 0;
  }
  void failed(uint32_t nowMs) {
    // Whatever asked for it, something is unsaved now: it is tried again. (A save that wasn't
    // preceded by markDirty, the cluster's show arriving for one, used to fail once and for all.)
    if (!dirty_) dirty_ = true, dirtyAt_ = nowMs;
    failAt_ = nowMs;
    if (fails_ < 0xFFFF) fails_++;
  }

 private:
  bool dirty_ = false;
  uint32_t dirtyAt_ = 0;
  uint32_t fails_ = 0;
  uint32_t failAt_ = 0;
};

}  // namespace aether
