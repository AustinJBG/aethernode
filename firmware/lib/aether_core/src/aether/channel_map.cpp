#include "channel_map.h"

namespace aether {

uint8_t dmxToFastconBrightness(uint8_t level) {
  const int v = (level * 127 + 127) / 255;  // rounded
  return LightCommand::clampBri(v);
}

LightCommand mapBrMesh5ch(const FixtureValues &v, WhiteSource white) {
  if (v.dim == 0) return LightCommand::off();
  const bool rgbZero = v.r == 0 && v.g == 0 && v.b == 0;
  if (rgbZero && v.w == 0) return LightCommand::off();

  if (rgbZero && white == WhiteSource::Auto) {
    const uint8_t level = static_cast<uint8_t>((v.dim * v.w + 127) / 255);
    if (level == 0) return LightCommand::off();
    return LightCommand::white(dmxToFastconBrightness(level));
  }
  const int r = v.r + v.w, g = v.g + v.w, b = v.b + v.w;
  const int m = r > g ? (r > b ? r : b) : (g > b ? g : b);
  auto fit = [&](int c) { return static_cast<uint8_t>(m <= 255 ? c : (c * 255 + m / 2) / m); };
  return LightCommand::color(dmxToFastconBrightness(v.dim), fit(r), fit(g), fit(b));
}

}  // namespace aether
