// The page's light tests that send raw commands to a light under a hold (Identify, steady): the
// LED test, the white match and the command tester. Which of them runs, on which light, and when
// each sends. Pure C++: web.cpp sends what this says, and ends the holds.
//
// A-140: each kept its own state, and stopping one (or Flash, or the blink test) ended every hold
// but left the others sending: a white match went on flipping a light against its restored look
// for up to a minute, an LED test for up to 16 s, and the LED test had no stop.
// A-141: deadlines were millis() + ms, with 0 for "none": one that came out at exactly 0 was
// never kept, and the command tester's hold, never cleared, read as on again from 24.9 days on.
#pragma once

#include <cstdint>

namespace aether {

// A deadline ms from now that's never 0 (0 is "none"), and whether one has come (none never does)
inline uint32_t armDeadline(uint32_t now, uint32_t ms) {
  const uint32_t t = now + ms;
  return t ? t : 1;
}
inline bool deadlinePassed(uint32_t deadline, uint32_t now) {
  return deadline && static_cast<int32_t>(now - deadline) >= 0;
}

class LightTests {
 public:
  static constexpr uint32_t kLedStepMs = 2000;
  static constexpr int kLedSteps = 8;
  static constexpr uint32_t kMatchHalfMs = 1500, kMatchMs = 60000;
  static constexpr uint32_t kRawHoldMs = 60000;
  static constexpr uint32_t kAfterHoldMs = 150;  // a new hold sends its own white first: after it

  enum class Kind : uint8_t { None, Led, Match, Raw };
  // How long the caller holds the light for each (Identify, steady)
  static uint32_t holdMs(Kind k);

  void startLed(uint8_t light, uint32_t now);
  void startMatch(uint8_t light, uint32_t now);
  // A command to send: at once if this light's tester hold is still on, else after the new hold's
  // own white
  void startRaw(uint8_t light, uint32_t now);
  // Ends that one (None: all of them). Returns its light, 0 if it wasn't running (the caller ends
  // that light's hold, or every hold for None).
  uint8_t stop(Kind k);
  // The tests on this light stop (but `keep`): its hold ended some other way (Flash stopped on
  // it), or another test starts on it
  void stopOn(uint8_t light, Kind keep = Kind::None);

  struct Send {
    Kind kind = Kind::None;
    uint8_t light = 0;
    int step = 0;  // the LED test's step (0-7), or the white match's half (0 white LEDs, 1 RGB white)
  };
  // What to send now: call each loop until it says None
  Send due(uint32_t now);

  bool running(Kind k) const;
  uint8_t light(Kind k) const;
  int ledStep() const { return ledStep_; }  // -1 = not running

 private:
  uint8_t ledLight_ = 0, matchLight_ = 0, rawLight_ = 0;
  int ledStep_ = -1;
  uint32_t ledStepAt_ = 0;
  uint8_t ledSent_ = 0;
  uint32_t matchStart_ = 0, matchUntil_ = 0;  // 0 = not running
  int matchPhase_ = -1;
  uint32_t rawSendAt_ = 0, rawHeldUntil_ = 0;  // 0 = none
};

}  // namespace aether
