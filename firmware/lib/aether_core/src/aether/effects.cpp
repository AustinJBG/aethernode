#include "effects.h"

#include <algorithm>
#include <cmath>

namespace aether {

namespace {

const char *const kNames[] = {"breathe", "chase", "rainbow", "flicker", "strobe"};

// Cheap repeatable noise for flicker: 0-255 from a light and a time step
uint8_t noise(uint32_t a, uint32_t b) {
  uint32_t x = a * 0x9E3779B1u ^ b * 0x85EBCA77u;
  x ^= x >> 15, x *= 0x2C1B3C6Du, x ^= x >> 12;
  return static_cast<uint8_t>(x >> 24);
}

uint8_t scale(uint8_t v, float k) { return static_cast<uint8_t>(std::lround(v * std::max(0.f, std::min(1.f, k)))); }

}  // namespace

const char *effectName(EffectType t) {
  // (a member shows the leader's effects by the number the leader sent: one from a later
  // firmware with more effects must not index past the table)
  const unsigned i = static_cast<unsigned>(t);
  return i < 5 ? kNames[i] : "effect";
}

bool parseEffect(const std::string &s, EffectType &t) {
  for (int i = 0; i < 5; i++)
    if (s == kNames[i]) return t = static_cast<EffectType>(i), true;
  return false;
}

uint8_t Effects::start(const EffectSpec &spec, uint32_t now) {
  if (spec.lights.empty() || run_.size() >= kMax) return 0;
  Running r;
  r.spec = spec;
  r.spec.periodMs = std::max<uint32_t>(100, std::min<uint32_t>(60000, spec.periodMs));
  r.startMs = now;
  // An id not in use
  for (int n = 0; n < 255; n++) {
    const uint8_t id = nextId_;
    nextId_ = nextId_ == 255 ? 1 : nextId_ + 1;
    if (std::none_of(run_.begin(), run_.end(), [&](const Running &x) { return x.id == id; })) {
      r.id = id;
      break;
    }
  }
  run_.push_back(r);
  return r.id;
}

bool Effects::stop(uint8_t id) {
  auto it = std::find_if(run_.begin(), run_.end(), [&](const Running &x) { return x.id == id; });
  if (it == run_.end()) return false;
  run_.erase(it);
  return true;
}

void Effects::apply(uint8_t lightId, FixtureValues &v, uint32_t now) const {
  for (const Running &r : run_) {
    const auto &ls = r.spec.lights;
    const auto at = std::find(ls.begin(), ls.end(), lightId);
    if (at == ls.end()) continue;
    const size_t k = static_cast<size_t>(at - ls.begin()), n = ls.size();
    const float size = r.spec.size / 255.f;
    const float offset = n > 1 ? static_cast<float>(k) / n * (r.spec.spread / 255.f) : 0.f;
    // The phase from whole milliseconds into this cycle (A-75: a float of the time since the start
    // lost its fraction as days went by: a 0.1 s effect froze after 9.7 days). Its start moves on
    // by whole cycles past 2^31 ms, so the clock's wrap at 49.7 days never lands mid-cycle.
    uint32_t el = now - r.startMs;
    if (el >= 0x80000000u) {
      r.startMs += el - el % r.spec.periodMs;
      el = now - r.startMs;
    }
    float ph = static_cast<float>(el % r.spec.periodMs) / r.spec.periodMs - offset;
    ph -= std::floor(ph);
    switch (r.spec.type) {
      case EffectType::Breathe: {
        const float wave = 0.5f - 0.5f * std::cos(6.2831853f * ph);  // 0..1, starts low
        v.dim = scale(v.dim, 1.f - size * (1.f - wave));
        break;
      }
      case EffectType::Chase: {
        // One light's share of the cycle lit, the rest dropped by `size`
        const float width = 1.f / std::max<size_t>(n, 2);
        v.dim = scale(v.dim, ph < width ? 1.f : 1.f - size);
        break;
      }
      case EffectType::Strobe:
        v.dim = scale(v.dim, ph < 0.5f ? 1.f : 1.f - size);
        break;
      case EffectType::Flicker: {
        const uint32_t step = static_cast<uint32_t>((now - r.startMs) / std::max<uint32_t>(40, r.spec.periodMs / 20));
        v.dim = scale(v.dim, 1.f - size * 0.8f * noise(lightId, step) / 255.f);
        break;
      }
      case EffectType::Rainbow: {
        // Hue wheel, full saturation, blended over the look's colour by `size`; white stays
        const float h = ph * 6.f;
        const int sec = static_cast<int>(h) % 6;
        const float f = h - std::floor(h);
        float rgb[3];
        switch (sec) {
          case 0: rgb[0] = 1, rgb[1] = f, rgb[2] = 0; break;
          case 1: rgb[0] = 1 - f, rgb[1] = 1, rgb[2] = 0; break;
          case 2: rgb[0] = 0, rgb[1] = 1, rgb[2] = f; break;
          case 3: rgb[0] = 0, rgb[1] = 1 - f, rgb[2] = 1; break;
          case 4: rgb[0] = f, rgb[1] = 0, rgb[2] = 1; break;
          default: rgb[0] = 1, rgb[1] = 0, rgb[2] = 1 - f; break;
        }
        uint8_t *c[3] = {&v.r, &v.g, &v.b};
        for (int i = 0; i < 3; i++) *c[i] = static_cast<uint8_t>(std::lround(*c[i] * (1 - size) + 255 * rgb[i] * size));
        break;
      }
    }
  }
}

}  // namespace aether
