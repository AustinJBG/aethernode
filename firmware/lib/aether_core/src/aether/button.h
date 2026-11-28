// BOOT button gestures. Pure C++: feed it the pin state and the time.
//
//   press (under 1 s)      -> Press: pairing mode on/off
//   hold 3-10 s, release   -> HoldAp: start the access point now
//   hold 10 s              -> HoldReset: fires while still held; resets network settings
//
// SPEC says "hold BOOT at power-up" for access-point mode, but on the ESP32 holding BOOT (GPIO0)
// during reset enters the bootloader, so the firmware never runs. The 3 s hold replaces it.
#pragma once

#include <cstdint>

namespace aether {

class ButtonGesture {
 public:
  enum class Event : uint8_t { None, Press, HoldAp, HoldReset };
  static constexpr uint32_t kDebounceMs = 30;
  static constexpr uint32_t kPressMaxMs = 1000;
  static constexpr uint32_t kApHoldMs = 3000;
  static constexpr uint32_t kResetHoldMs = 10000;

  Event update(bool down, uint32_t nowMs);

  bool down() const { return stable_; }
  // How long the button has been held (0 if up), for LED feedback while holding
  uint32_t heldMs(uint32_t nowMs) const { return stable_ ? nowMs - downSince_ : 0; }

 private:
  bool raw_ = false, stable_ = false, resetFired_ = false;
  uint32_t rawSince_ = 0, downSince_ = 0;
};

}  // namespace aether
