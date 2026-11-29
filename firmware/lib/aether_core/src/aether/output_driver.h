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
  bool operator==(const FixtureValues &o) const {
    return dim == o.dim && r == o.r && g == o.g && b == o.b && w == o.w && ct == o.ct && gm == o.gm;
  }
  bool operator!=(const FixtureValues &o) const { return !(*this == o); }
};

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
};

}  // namespace aether
