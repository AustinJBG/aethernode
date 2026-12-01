// Effects: live movement on top of the look (breathe, chase, rainbow, flicker, strobe). Pure C++.
//
// An effect runs over a list of lights, in order. Each light's place in the list shifts its phase
// by `spread` of a cycle split between them, so a chase or rainbow travels along the list. The
// merger applies effects to a light's merged look (after priority, before the masters), so
// recording a look stores the look underneath, and park and identify sit above effects.
//
// The bulbs take about 16 commands a second shared by every light that's changing, so effects on
// many lights, or fast ones, step rather than glide.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "output_driver.h"

namespace aether {

enum class EffectType : uint8_t { Breathe, Chase, Rainbow, Flicker, Strobe };
const char *effectName(EffectType t);
bool parseEffect(const std::string &s, EffectType &t);

struct EffectSpec {
  EffectType type = EffectType::Breathe;
  std::vector<uint8_t> lights;  // in order
  uint32_t periodMs = 2000;     // one cycle (100-60000)
  uint8_t size = 255;           // depth: 0 = no effect, 255 = full
  uint8_t spread = 255;         // phase offset across the lights: 0 = all together, 255 = one cycle
};

class Effects {
 public:
  static constexpr size_t kMax = 8;
  struct Running {
    uint8_t id = 0;
    EffectSpec spec;
    mutable uint32_t startMs = 0;  // (moved on by whole cycles as it runs: see apply)
  };

  // Starts an effect; returns its id (1-255), or 0 if kMax are running or the spec is empty.
  uint8_t start(const EffectSpec &spec, uint32_t now);
  bool stop(uint8_t id);
  void stopAll() { run_.clear(); }
  bool any() const { return !run_.empty(); }
  const std::vector<Running> &running() const { return run_; }

  // Applies every effect that covers this light, in start order
  void apply(uint8_t lightId, FixtureValues &v, uint32_t now) const;

 private:
  std::vector<Running> run_;
  uint8_t nextId_ = 1;
};

}  // namespace aether
