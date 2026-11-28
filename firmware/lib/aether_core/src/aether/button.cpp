#include "button.h"

namespace aether {

ButtonGesture::Event ButtonGesture::update(bool down, uint32_t now) {
  if (down != raw_) {
    raw_ = down;
    rawSince_ = now;
  }
  if (raw_ != stable_ && now - rawSince_ >= kDebounceMs) {
    stable_ = raw_;
    if (stable_) {
      downSince_ = rawSince_;
      resetFired_ = false;
    } else {
      const uint32_t held = rawSince_ - downSince_;
      if (resetFired_) return Event::None;
      if (held < kPressMaxMs) return Event::Press;
      if (held >= kApHoldMs) return Event::HoldAp;
      return Event::None;  // 1-3 s: ignored, so a slow press doesn't do something unexpected
    }
  }
  if (stable_ && !resetFired_ && now - downSince_ >= kResetHoldMs) {
    resetFired_ = true;
    return Event::HoldReset;
  }
  return Event::None;
}

}  // namespace aether
