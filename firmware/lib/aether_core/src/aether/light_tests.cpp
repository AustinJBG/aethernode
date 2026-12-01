#include "light_tests.h"

namespace aether {

uint32_t LightTests::holdMs(Kind k) {
  switch (k) {
    case Kind::Led: return kLedStepMs * kLedSteps + 200;
    case Kind::Match: return kMatchMs + 200;
    case Kind::Raw: return kRawHoldMs;
    default: return 0;
  }
}

void LightTests::startLed(uint8_t light, uint32_t now) {
  ledLight_ = light;
  ledStep_ = 0;
  ledStepAt_ = now;
  ledSent_ = 0;
}

void LightTests::startMatch(uint8_t light, uint32_t now) {
  matchLight_ = light;
  matchStart_ = now + kAfterHoldMs;
  matchUntil_ = armDeadline(matchStart_, kMatchMs);
  matchPhase_ = -1;
}

void LightTests::startRaw(uint8_t light, uint32_t now) {
  const bool held = rawHeldUntil_ && rawLight_ == light && !deadlinePassed(rawHeldUntil_, now);
  rawLight_ = light;
  rawHeldUntil_ = armDeadline(now, kRawHoldMs);
  rawSendAt_ = armDeadline(now, held ? 0 : kAfterHoldMs);
}

uint8_t LightTests::stop(Kind k) {
  uint8_t l = 0;
  if ((k == Kind::Led || k == Kind::None) && ledStep_ >= 0) l = ledLight_, ledStep_ = -1;
  if ((k == Kind::Match || k == Kind::None) && matchUntil_) l = matchLight_, matchUntil_ = 0;
  if ((k == Kind::Raw || k == Kind::None) && rawHeldUntil_) l = rawLight_, rawHeldUntil_ = rawSendAt_ = 0;
  return l;
}

void LightTests::stopOn(uint8_t light, Kind keep) {
  if (keep != Kind::Led && ledStep_ >= 0 && ledLight_ == light) stop(Kind::Led);
  if (keep != Kind::Match && matchUntil_ && matchLight_ == light) stop(Kind::Match);
  if (keep != Kind::Raw && rawHeldUntil_ && rawLight_ == light) stop(Kind::Raw);
}

LightTests::Send LightTests::due(uint32_t now) {
  Send s;
  if (ledStep_ >= 0) {
    // Each step goes twice: 150 ms in (after the hold's own white, sent as the test starts) and
    // again at 1 s, in case the bulb missed it
    uint32_t in = now - ledStepAt_;
    if (in >= kLedStepMs) {
      ledStepAt_ = now, in = 0, ledSent_ = 0;
      if (++ledStep_ >= kLedSteps) ledStep_ = -1;
    }
    if (ledStep_ >= 0 && ((ledSent_ == 0 && in >= kAfterHoldMs) || (ledSent_ == 1 && in >= 1000))) {
      ledSent_++;
      s.kind = Kind::Led, s.light = ledLight_, s.step = ledStep_;
      return s;
    }
  }
  if (matchUntil_ && static_cast<int32_t>(now - matchStart_) >= 0) {
    if (deadlinePassed(matchUntil_, now)) {
      matchUntil_ = 0;  // (its hold ends by itself just after)
    } else {
      const int phase = static_cast<int>(((now - matchStart_) / kMatchHalfMs) % 2);
      if (phase != matchPhase_) {
        matchPhase_ = phase;
        s.kind = Kind::Match, s.light = matchLight_, s.step = phase;
        return s;
      }
    }
  }
  if (deadlinePassed(rawSendAt_, now)) {
    rawSendAt_ = 0;
    s.kind = Kind::Raw, s.light = rawLight_;
    return s;
  }
  if (deadlinePassed(rawHeldUntil_, now)) rawHeldUntil_ = 0;  // (A-141: never read as on again)
  return s;
}

bool LightTests::running(Kind k) const {
  switch (k) {
    case Kind::Led: return ledStep_ >= 0;
    case Kind::Match: return matchUntil_ != 0;
    case Kind::Raw: return rawHeldUntil_ != 0;
    default: return ledStep_ >= 0 || matchUntil_ || rawHeldUntil_;
  }
}

uint8_t LightTests::light(Kind k) const {
  return k == Kind::Led ? ledLight_ : k == Kind::Match ? matchLight_ : k == Kind::Raw ? rawLight_ : 0;
}

}  // namespace aether
