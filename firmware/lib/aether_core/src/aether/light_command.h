// One FastCon light state, as the bulb understands it. Pure C++, no ESP32 calls.
#pragma once

#include <cstdint>

namespace aether {

struct LightCommand {
  enum class Kind : uint8_t {
    Off,    // light off
    On,     // on at a brightness, bulb keeps its own last colour (short 1-byte form)
    Color,  // on at a brightness with an RGB colour (warm/cold too: does the bulb mix them? the LED test asks)
    White,  // on at a brightness in white mode (warm/cold white LEDs)
  };

  Kind kind = Kind::Off;
  uint8_t brightness = 0;  // 1..127 (FastCon range); ignored for Off
  uint8_t r = 0, g = 0, b = 0;
  uint8_t warm = 0x7f, cold = 0x7f;  // white mode levels (0x7f/0x7f is the app's capture)

  static LightCommand off() { return LightCommand{}; }
  static LightCommand on(uint8_t bri) {
    LightCommand c;
    c.kind = Kind::On;
    c.brightness = clampBri(bri);
    return c;
  }
  static LightCommand color(uint8_t bri, uint8_t r, uint8_t g, uint8_t b, uint8_t warm = 0, uint8_t cold = 0) {
    LightCommand c;
    c.kind = Kind::Color;
    c.brightness = clampBri(bri);
    c.r = r;
    c.g = g;
    c.b = b;
    c.warm = warm;
    c.cold = cold;
    return c;
  }
  static LightCommand white(uint8_t bri, uint8_t warm = 0x7f, uint8_t cold = 0x7f) {
    LightCommand c;
    c.kind = Kind::White;
    c.brightness = clampBri(bri);
    c.warm = warm;
    c.cold = cold;
    return c;
  }

  static uint8_t clampBri(int v) { return static_cast<uint8_t>(v < 1 ? 1 : (v > 127 ? 127 : v)); }

  bool operator==(const LightCommand &o) const {
    if (kind != o.kind) return false;
    switch (kind) {
      case Kind::Off: return true;
      case Kind::On: return brightness == o.brightness;
      case Kind::Color:
        return brightness == o.brightness && r == o.r && g == o.g && b == o.b && warm == o.warm && cold == o.cold;
      case Kind::White: return brightness == o.brightness && warm == o.warm && cold == o.cold;
    }
    return false;
  }
  bool operator!=(const LightCommand &o) const { return !(*this == o); }
};

}  // namespace aether
