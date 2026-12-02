#include "patch.h"

namespace aether {

uint8_t footprint(Personality p) {
  switch (p) {
    case Personality::Ch5: return 5;
    case Personality::Ch4: return 4;
    case Personality::Ch1: return 1;
    case Personality::Ch7: return 7;
    case Personality::Ch9: return 9;
  }
  return 5;
}

uint8_t applyCurve(DimmerCurve c, uint8_t minLevel, uint8_t v) {
  if (v == 0) return 0;
  uint32_t out = v;
  switch (c) {
    case DimmerCurve::Linear: break;
    case DimmerCurve::Square: out = (static_cast<uint32_t>(v) * v + 127) / 255; break;
    case DimmerCurve::SCurve: {
      // smoothstep: 3x^2 - 2x^3, in fixed point (x = v/255)
      const uint64_t x = v;
      out = static_cast<uint32_t>((3 * x * x * 255 - 2 * x * x * x + 255 * 255 / 2) / (255 * 255));
      break;
    }
  }
  if (out < minLevel) out = minLevel;
  if (out == 0) out = 1;  // non-zero in, non-zero out
  return static_cast<uint8_t>(out > 255 ? 255 : out);
}

uint8_t fxFromDmx(uint8_t v) {
  // 0-9 none, then 16 values per effect (10-25 the first, ... 234-249 the 15th), 250-255 none
  if (v < 10 || v >= 10 + 16 * kFxCount) return 0;
  return static_cast<uint8_t>(1 + (v - 10) / 16);
}

int Patch::indexOfLight(uint8_t lightId) const {
  for (size_t i = 0; i < fixtures_.size(); i++)
    if (fixtures_[i].lightId == lightId) return static_cast<int>(i);
  return -1;
}

bool Patch::add(const PatchedFixture &f) {
  const uint16_t fp = footprint(f.personality);
  if (f.lightId == 0 || f.universe == 0 || f.address == 0 || f.address + fp - 1 > 512) return false;
  if (indexOfLight(f.lightId) >= 0) return false;
  for (const PatchedFixture &o : fixtures_) {
    if (o.universe != f.universe) continue;
    const uint16_t ofp = footprint(o.personality);
    const bool overlap = f.address < o.address + ofp && o.address < f.address + fp;
    if (overlap) return false;
  }
  fixtures_.push_back(f);
  return true;
}

bool Patch::autoAddress(const std::vector<uint8_t> &lightIds, uint16_t universe, uint16_t start, Personality p) {
  uint16_t addr = start;
  for (uint8_t id : lightIds) {
    PatchedFixture f;
    f.lightId = id;
    f.universe = universe;
    f.address = addr;
    f.personality = p;
    if (!add(f)) return false;
    addr = static_cast<uint16_t>(addr + footprint(p));
  }
  return true;
}

bool Patch::decode(size_t i, const uint8_t *slots, size_t slotCount, FixtureValues &out) const {
  const PatchedFixture &f = fixtures_[i];
  const size_t first = f.address - 1;
  if (first + footprint(f.personality) > slotCount) return false;
  const uint8_t *c = slots + first;
  switch (f.personality) {
    case Personality::Ch5:
      out.dim = c[0], out.r = c[1], out.g = c[2], out.b = c[3], out.w = c[4];
      break;
    case Personality::Ch4:
      out.dim = 255, out.r = c[0], out.g = c[1], out.b = c[2], out.w = c[3];
      break;
    case Personality::Ch1:
      out = f.fixedColor;
      out.dim = c[0];
      break;
    case Personality::Ch7:
      out.dim = c[0], out.r = c[1], out.g = c[2], out.b = c[3], out.w = c[4], out.ct = c[5], out.gm = c[6];
      break;
    case Personality::Ch9:
      out.dim = c[0], out.r = c[1], out.g = c[2], out.b = c[3], out.w = c[4], out.ct = c[5], out.gm = c[6];
      out.setFx(fxFromDmx(c[7]), fxStepOfRate(c[8]));
      break;
  }
  out.dim = applyCurve(f.curve, f.minLevel, out.dim);
  return true;
}

}  // namespace aether
