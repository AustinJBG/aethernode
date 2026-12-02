// Output driver interface: one driver per light protocol. Pure C++.
#pragma once

#include <cstdint>

namespace aether {

// One fixture's channels, DMX-style (0..255 each). BR Mesh uses the 5-channel profile.
struct FixtureValues {
  uint8_t dim = 0;
  uint8_t r = 0, g = 0, b = 0, w = 0;
  // White's colour temperature and green/magenta tint, for lights that have them (Aputure).
  // 0 = the light's own setting; ct 1-255 spans kCtMinK-kCtMaxK, gm 1-255 spans -10..+10
  // (128 = none). See ctKelvin and gmTint.
  uint8_t ct = 0, gm = 0;
  // The light's own built-in effect, for lights that have them (Aputure). One byte, as there are
  // hundreds of these: the effect in the low 4 bits (0 = none, 1-15, see sidus::effectName), its
  // rate step in the high 4 (0 = the effect's default, 1-11 slowest to fastest: the light has 11).
  // The look's dim sets its intensity, and its colour or white the effect's where it takes one.
  uint8_t fx = 0;
  uint8_t fxEffect() const { return fx & 0x0F; }
  uint8_t fxStep() const { return fx >> 4; }
  void setFx(uint8_t effect, uint8_t step) {
    fx = static_cast<uint8_t>((effect > 15 ? 0 : effect) | (step > 11 ? 11 : step) << 4);
  }
  bool operator==(const FixtureValues &o) const {
    return dim == o.dim && r == o.r && g == o.g && b == o.b && w == o.w && ct == o.ct && gm == o.gm && fx == o.fx;
  }
  bool operator!=(const FixtureValues &o) const { return !(*this == o); }
};

// An effect's rate as a channel (0 = the effect's default, 1-255 slowest to fastest) and its step
inline uint8_t fxStepOfRate(uint8_t rate) { return rate ? static_cast<uint8_t>(1 + ((rate - 1) * 10 + 127) / 254) : 0; }
inline uint8_t fxRateOfStep(uint8_t step) {
  return step ? static_cast<uint8_t>(1 + ((step > 11 ? 10 : step - 1) * 254 + 5) / 10) : 0;
}

// An effect that runs once per message (FixtureValues::fxEffect numbering): Explosion bursts once,
// then the light waits. A look's Go and the Fire button send it again.
inline bool fxOneShot(uint8_t effect) { return effect == 8; }

constexpr uint16_t kCtMinK = 2000, kCtMaxK = 10000;
// 0 = none (the light's own)
inline uint16_t ctKelvin(uint8_t ct) {
  return ct ? static_cast<uint16_t>(kCtMinK + (static_cast<uint32_t>(ct - 1) * (kCtMaxK - kCtMinK) + 127) / 254) : 0;
}
inline uint8_t kelvinCt(uint32_t k) {
  if (!k) return 0;
  k = k < kCtMinK ? kCtMinK : k > kCtMaxK ? kCtMaxK : k;
  return static_cast<uint8_t>(1 + ((k - kCtMinK) * 254 + (kCtMaxK - kCtMinK) / 2) / (kCtMaxK - kCtMinK));
}
// -10..+10 (0 for none)
inline int gmTint(uint8_t gm) {
  if (!gm) return 0;
  const int x = (static_cast<int>(gm) - 128) * 10;
  return x >= 0 ? (x + 63) / 127 : -((-x + 63) / 127);
}
inline uint8_t tintGm(int t) {
  t = t < -10 ? -10 : t > 10 ? 10 : t;
  const int x = 128 + (t * 127 + (t >= 0 ? 5 : -5)) / 10;
  return static_cast<uint8_t>(x < 1 ? 1 : x > 255 ? 255 : x);
}
// A fade of ct or gm: from or to "the light's own" (0) changes at once
inline uint8_t fadeWhite(uint8_t a, uint8_t b, float t) {
  if (!a || !b) return b;
  return static_cast<uint8_t>(a + (static_cast<float>(b) - a) * t + 0.5f);
}

struct DriverStatus {
  const char *name = "";
  bool ready = false;
  uint32_t sends = 0;           // transmissions put on air, including repeats
  uint32_t valuesSent = 0;      // distinct values sent (first transmission of each)
  uint32_t superseded = 0;      // queued values replaced by a newer one before they were sent
  uint32_t skippedUnchanged = 0;
  uint32_t errors = 0;
  uint32_t queueDepth = 0;
  uint32_t maxQueueDepth = 0;
  uint32_t latencyMinMs = 0;    // value set -> first transmission starts
  uint32_t latencyMaxMs = 0;
  uint32_t latencyAvgMs = 0;
};

class OutputDriver {
 public:
  virtual ~OutputDriver() = default;
  virtual bool begin() = 0;
  virtual void setFixture(uint16_t id, const FixtureValues &values) = 0;
  virtual void tick() = 0;  // sends queued changes; call every loop
  virtual DriverStatus status() const = 0;
  // Sends the light's effect again, so a one-shot one (Explosion) fires once more. Lights without
  // built-in effects ignore it.
  virtual void fire(uint16_t id) { (void)id; }
  // Puts the light to sleep (powered down), for lights that have it (Aputure): it dims to 0
  // first. A level wakes it. Others ignore it (they're off at 0).
  virtual void sleep(uint16_t id) { (void)id; }
  // The light may not have the state the driver last sent it (another node was sending to it):
  // its next value goes out even if it's unchanged, with whatever else the light needs (power).
  virtual void resend(uint16_t id) { (void)id; }
  // Counts up whenever the driver dropped values it was holding: NodeCore then sends every
  // light's value again
  virtual uint32_t cleared() const { return 0; }
};

}  // namespace aether
