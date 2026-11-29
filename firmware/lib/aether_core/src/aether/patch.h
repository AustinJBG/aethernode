// Patch: which DMX channels drive which fixture, through which personality and dimmer curve.
// Pure C++. Phase 2 hard-codes the patch; Phase 3 loads it from config.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "output_driver.h"

namespace aether {

enum class Personality : uint8_t {
  Ch5,  // Dim, R, G, B, W (default)
  Ch4,  // R, G, B, W; level comes from the colour values
  Ch1,  // Dim only, colour fixed in the patch
  Ch7,  // Dim, R, G, B, W, colour temperature, green/magenta (Aputure: see FixtureValues)
  Ch9,  // Ch7, then the light's built-in effect and its rate (Aputure)
};

enum class DimmerCurve : uint8_t { Linear, Square, SCurve };

uint8_t footprint(Personality p);

// The effect channel (Ch9): its DMX value to FixtureValues::fx. 0-9 is none, then a band of 16
// values per effect, in sidus::effectName's order (10-25 the first, 234-249 the last).
constexpr uint8_t kFxCount = 15;
uint8_t fxFromDmx(uint8_t v);

// Applies a dimmer curve, then the minimum level (any non-zero input gives at least minLevel, so
// the bottom of a fade doesn't cut out early). 0 stays 0.
uint8_t applyCurve(DimmerCurve c, uint8_t minLevel, uint8_t v);

struct PatchedFixture {
  uint8_t lightId = 0;     // BR Mesh light ID (driver's fixture ID)
  uint16_t universe = 1;   // sACN numbering (1-63999)
  uint16_t address = 1;    // 1-512, first channel
  Personality personality = Personality::Ch5;
  DimmerCurve curve = DimmerCurve::Linear;
  uint8_t minLevel = 0;
  FixtureValues fixedColor{255, 255, 255, 255, 0};  // Ch1 only: R, G, B, W used (dim ignored)
};

class Patch {
 public:
  // Adds a fixture; fails if it overlaps another fixture's channels or the light is already patched
  bool add(const PatchedFixture &f);
  void clear() { fixtures_.clear(); }
  size_t size() const { return fixtures_.size(); }
  const PatchedFixture &operator[](size_t i) const { return fixtures_[i]; }
  // Index of the fixture driving this light, or -1
  int indexOfLight(uint8_t lightId) const;

  // Patches `count` lights on consecutive addresses: fixture N at start + (N-1) x footprint.
  // SPEC: one universe of 5-channel fixtures holds 102 lights.
  bool autoAddress(const std::vector<uint8_t> &lightIds, uint16_t universe, uint16_t start, Personality p);

  // Reads fixture i's channels from a universe's slots (slot 0 = DMX address 1) and returns the
  // DMX-style values (dim, r, g, b, w) after the personality and dimmer curve.
  // Returns false if the universe data doesn't reach the fixture's channels.
  bool decode(size_t i, const uint8_t *slots, size_t slotCount, FixtureValues &out) const;

 private:
  std::vector<PatchedFixture> fixtures_;
};

}  // namespace aether
