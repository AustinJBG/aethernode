#include "sidus.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace aether {
namespace sidus {

namespace {

void setBits(uint8_t *o, int pos, int width, uint32_t v) {
  for (int b = 0; b < width; b++)
    if (v & (1u << b)) o[(pos + b) / 8] |= static_cast<uint8_t>(1u << ((pos + b) % 8));
}

void finish(uint8_t o[kPayload], uint8_t type) {
  o[9] = type;
  uint8_t s = 0;
  for (size_t i = 1; i < kPayload; i++) s = static_cast<uint8_t>(s + o[i]);
  o[0] = s;
}

uint16_t clampV(int v) { return static_cast<uint16_t>(v < 0 ? 0 : v > 1000 ? 1000 : v); }

}  // namespace

void intensity(uint8_t o[kPayload], uint16_t v) {
  memset(o, 0, kPayload);
  setBits(o, 62, 10, clampV(v));
  finish(o, 0x8F);
}

// Kelvin in tens, 80-2000: above 1000 (10 000 K) the field holds the tens over 1000 and a flag
// says so (0.18 and before sent the 10-bit truncation, wrong above 10 000 K)
void putKelvin(uint8_t *o, uint16_t kelvin, int flagBit, int cctBit) {
  int t = (kelvin + 5) / 10;
  t = t < 80 ? 80 : t > 2000 ? 2000 : t;
  if (t > 1000) setBits(o, flagBit, 1, 1), t -= 1000;
  setBits(o, cctBit, 10, static_cast<uint32_t>(t));
}

void cct(uint8_t o[kPayload], uint16_t kelvin, uint16_t v, int gm) {
  memset(o, 0, kPayload);
  int g = gm + 10;
  g = g < 0 ? 0 : g > 20 ? 20 : g;
  setBits(o, 62, 10, clampV(v));
  putKelvin(o, kelvin, 42, 52);
  setBits(o, 45, 7, static_cast<uint32_t>(g));
  finish(o, 0x82);
}

void hsi(uint8_t o[kPayload], uint16_t hue, uint8_t sat, uint16_t v) {
  memset(o, 0, kPayload);
  setBits(o, 62, 10, clampV(v));
  setBits(o, 53, 9, hue % 361);
  setBits(o, 46, 7, sat > 100 ? 100 : sat);
  finish(o, 0x81);
}

void power(uint8_t o[kPayload], bool on) {
  memset(o, 0, kPayload);
  o[8] = on ? 1 : 0;
  finish(o, 0x8C);
}

// Sidus Link's RGBWProtocol, RGB only: power, intensity at 12, the whites (22, 32) zero, then
// blue at 42, green at 52, red at 62
void rgb(uint8_t o[kPayload], uint16_t r, uint16_t g, uint16_t b, uint16_t v) {
  memset(o, 0, kPayload);
  setBits(o, 8, 1, 1);
  setBits(o, 12, 10, clampV(v));
  setBits(o, 42, 10, clampV(b));
  setBits(o, 52, 10, clampV(g));
  setBits(o, 62, 10, clampV(r));
  finish(o, 0x84);
}


namespace {
const char *const kEffectNames[kEffects] = {"Club lights", "Paparazzi", "Lightning", "TV", "Candle",
                                            "Fire", "Strobe", "Explosion", "Faulty bulb", "Pulsing",
                                            "Welding", "Cop car", "Colour chase", "Party lights", "Fireworks"};
// A white effect's colour temperature: flag, green/magenta (neutral) and kelvin fields
void putWhite(uint8_t *o, uint16_t kelvin, int flagBit, int gmBit, int cctBit) {
  setBits(o, gmBit, 7, 10);
  putKelvin(o, kelvin, flagBit, cctBit);
}
}  // namespace

const char *effectName(uint8_t code) { return code < kEffects ? kEffectNames[code] : ""; }

uint8_t effectMaxFrequency(uint8_t code) { return code == 1 || code == 11 ? 10 : 11; }

// Codes 6-10 keep intensity at bit 46 and frequency at 56; the rest at 54 and 50. The fields are
// Sidus Link's defaults (the reference table), with white or colour where the effect takes one.
void effect(uint8_t o[kPayload], uint8_t code, uint16_t v, uint8_t freq, const EffectLook &look) {
  memset(o, 0, kPayload);
  if (code >= kEffects) return effectOff(o);
  const uint8_t mx = effectMaxFrequency(code);
  const uint8_t f = !freq ? 5 : freq > mx ? mx : freq;
  const bool low = code >= 6 && code <= 10;
  switch (code) {
    case 1: putWhite(o, look.kelvin, 30, 33, 40); break;  // Paparazzi
    case 2:                                               // Lightning: speed 5, automatic strikes
      putWhite(o, look.kelvin, 24, 33, 40);
      setBits(o, 27, 4, 5), setBits(o, 31, 2, 2);
      break;
    case 6:  // Strobe and Explosion: colour mode (1) as their presets, in the look's colour (Faulty
    case 7:  // bulb's colour fields: saturation at 30, hue at 37); a white look flashes white
      setBits(o, 28, 2, code == 6 ? 2 : 1);
      setBits(o, 30, 7, look.colour ? (look.sat > 100 ? 100 : look.sat) : 0);
      if (look.colour) setBits(o, 37, 9, look.hue % 361);
      setBits(o, 60, 4, 1);
      break;
    case 8:  // Faulty bulb and Pulsing: white (mode 0) or a colour (mode 1), speed 5, automatic
    case 9:
      if (look.colour) {
        setBits(o, 24, 4, 5), setBits(o, 28, 2, 2);
        setBits(o, 30, 7, look.sat > 100 ? 100 : look.sat);
        setBits(o, 37, 9, look.hue % 361);
        setBits(o, 60, 4, 1);
      } else {
        putWhite(o, look.kelvin, 20, 29, 36);
        setBits(o, 23, 4, 5), setBits(o, 27, 2, 2);
      }
      break;
    case 10: setBits(o, 21, 5, 18), setBits(o, 28, 2, 2), setBits(o, 30, 7, 100), setBits(o, 60, 4, 1); break;  // Welding
    case 11: setBits(o, 46, 4, 2); break;                            // Cop car
    case 12: case 13: setBits(o, 43, 7, 100); break;                 // Colour chase, Party lights
    default: break;  // Club lights, TV, Candle, Fire, Fireworks: frequency only
  }
  setBits(o, low ? 56 : 50, 4, f);
  setBits(o, 8, 1, 1);  // run
  setBits(o, low ? 46 : 54, 10, clampV(v));
  o[8] = code;
  finish(o, 0x87);
}

void effectOff(uint8_t o[kPayload]) {
  memset(o, 0, kPayload);
  o[8] = 15;
  finish(o, 0x87);
}

bool render(const FixtureValues &v, uint16_t kelvin, bool rgbOnly, uint8_t out[kPayload], bool rgbMode) {
  if (!v.dim) return false;
  // dim x level (both 0-255) -> 0-1000, at least 0.1% when anything is lit
  auto scale = [&](unsigned level) {
    const unsigned x = (v.dim * level * 1000u + 32512u) / 65025u;
    return static_cast<uint16_t>(x ? x : 1);
  };
  const bool noColour = !v.r && !v.g && !v.b;
  const uint16_t k = v.ct ? ctKelvin(v.ct) : kelvin;
  const bool white = noColour || (v.r == v.g && v.g == v.b);
  // A colour (W lifts all three, which pales it), as hue and saturation
  const int r = std::min(255, v.r + v.w), g = std::min(255, v.g + v.w), b = std::min(255, v.b + v.w);
  const int mx = std::max(r, std::max(g, b)), mn = std::min(r, std::min(g, b));
  const int d = mx - mn;
  double h = 0;
  if (d) {
    if (mx == r) h = 60.0 * (g - b) / d;
    else if (mx == g) h = 60.0 * (b - r) / d + 120;
    else h = 60.0 * (r - g) / d + 240;
    if (h < 0) h += 360;
  }
  const int hue = static_cast<int>(std::lround(h)) % 360;
  const int sat = mx ? static_cast<int>(std::lround(100.0 * d / mx)) : 0;
  // The light's own effect: lit by dim alone, with this colour or white where it takes one
  if (v.fxEffect()) {
    const uint8_t code = static_cast<uint8_t>(v.fxEffect() - 1);
    EffectLook look;
    look.kelvin = k;
    look.colour = !white;
    look.hue = static_cast<uint16_t>(hue), look.sat = static_cast<uint8_t>(sat);
    effect(out, code, scale(255), v.fxStep(), look);
    return true;
  }
  if (noColour && !v.w) return false;  // nothing lit
  if (white) {  // white: W, or equal R, G and B, add up
    const unsigned level = std::min(255u, static_cast<unsigned>(v.r) + v.w);
    if (rgbOnly && rgbMode) {
      const uint16_t c = static_cast<uint16_t>((level * 1000u + 254u) / 255u);
      rgb(out, c, c, c, scale(255));
    } else if (rgbOnly) {
      hsi(out, 0, 0, scale(level));
    } else {
      cct(out, k, scale(level), gmTint(v.gm));
    }
    return true;
  }
  if (rgbMode) {  // the channels as they are (Sidus Link rounds up), intensity from dim
    auto c = [](int x) { return static_cast<uint16_t>((static_cast<unsigned>(x) * 1000u + 254u) / 255u); };
    rgb(out, c(r), c(g), c(b), scale(255));
    return true;
  }
  hsi(out, static_cast<uint16_t>(hue), static_cast<uint8_t>(sat), scale(static_cast<unsigned>(mx)));
  return true;
}

}  // namespace sidus

// ---- driver ------------------------------------------------------------------------------------

SidusDriver::Light *SidusDriver::find(uint16_t id) {
  for (Light &l : lights_)
    if (l.cfg.lightId == id) return &l;
  return nullptr;
}

const SidusDriver::Light *SidusDriver::find(uint16_t id) const {
  for (const Light &l : lights_)
    if (l.cfg.lightId == id) return &l;
  return nullptr;
}

void SidusDriver::configure(const std::vector<SidusLight> &lights) {
  std::vector<Light> next;
  for (const SidusLight &c : lights) {
    Light l;
    const Light *old = find(c.lightId);
    if (old && old->cfg.addr == c.addr) {
      l = *old;
    }
    const bool rerender =
        old && l.set && (old->cfg.kelvin != c.kelvin || old->cfg.rgbOnly != c.rgbOnly || old->cfg.rgb != c.rgb);
    l.cfg = c;
    if (rerender) update(l, clock_.millis());
    next.push_back(l);
  }
  lights_ = next;
  if (cursor_ >= lights_.size()) cursor_ = 0;
}

void SidusDriver::setFixture(uint16_t id, const FixtureValues &v) {
  Light *l = find(id);
  if (!l || (l->set && v == l->vals)) return;
  uint8_t p[sidus::kPayload];
  const bool lit = sidus::render(v, l->cfg.kelvin, l->cfg.rgbOnly, p, l->cfg.rgb);
  l->set = true;
  l->vals = v;
  if (lit) l->look = v, l->asleep = false;  // a level wakes it
  values_++;
  update(*l, clock_.millis());
}

void SidusDriver::sleep(uint16_t id) {
  Light *l = find(id);
  if (!l) return;
  l->set = true;
  l->asleep = true;
  update(*l, clock_.millis());
}

void SidusDriver::update(Light &l, uint32_t now) {
  const bool wasSettled = l.shown == l.target;
  uint8_t p[sidus::kPayload];
  // The level in whole %, rounded up so the faintest light is 1%
  l.target = !l.asleep && sidus::render(l.vals, l.cfg.kelvin, l.cfg.rgbOnly, p, l.cfg.rgb)
                 ? static_cast<uint8_t>((l.vals.dim * 100u + 254u) / 255u)
                 : 0;
  if (wasSettled && l.cfg.speed) l.rampMs = now - 1000u / l.cfg.speed;  // its first step at once
  step(l, now);
  show(l);
}

void SidusDriver::step(Light &l, uint32_t now) {
  if (l.shown == l.target) return;
  // No speed: as set. Effects aren't stepped (sent again they start over), nor leaving one.
  if (!l.cfg.speed || l.look.fxEffect() || l.fxHave) {
    l.shown = l.target;
    return;
  }
  const uint32_t per = 1000u / l.cfg.speed;
  if (now - l.rampMs < per) return;
  const uint32_t n = (now - l.rampMs) / per;
  l.rampMs += n * per;
  const int d = static_cast<int>(l.target) - l.shown;
  const int m = static_cast<int>(std::min<uint32_t>(n, static_cast<uint32_t>(d < 0 ? -d : d)));
  l.shown = static_cast<uint8_t>(l.shown + (d < 0 ? -m : m));
}

void SidusDriver::show(Light &l) {
  uint8_t p[sidus::kPayload];
  bool lit = false;
  if (l.shown) {
    FixtureValues s = l.look;
    s.dim = l.shown == l.target ? l.vals.dim : static_cast<uint8_t>((l.shown * 255u + 50u) / 100u);
    lit = sidus::render(s, l.cfg.kelvin, l.cfg.rgbOnly, p, l.cfg.rgb);
  }
  if (!lit) {  // dark, still on
    if (l.cfg.rgbOnly) sidus::hsi(p, 0, 0, 0);
    else sidus::cct(p, l.cfg.kelvin, 0);
  }
  if (!memcmp(p, l.want, sidus::kPayload)) return;
  memcpy(l.want, p, sidus::kPayload);
  l.refreshDue = false;
}

void SidusDriver::fire(uint16_t id) {
  Light *l = find(id);
  if (!l || !l->set || l->asleep || l->want[9] != 0x87 || l->want[8] >= sidus::kEffects) return;
  l->haveState = false;   // the effect goes again
  l->last = Item::None;   // as a new state: with its copies
}

SidusDriver::Item SidusDriver::next(const Light &l) const {
  if (!l.set) return Item::None;
  // Asleep: once it's dark (or if it isn't on), powered down
  const bool settled = l.shown == l.target && l.haveState && !memcmp(l.have, l.want, sidus::kPayload) &&
                       !(l.last == Item::State && l.copiesLeft);
  if (l.asleep && (l.power != 1 || settled)) {
    if (l.power != 0 || (l.last == Item::Off && l.copiesLeft)) return Item::Off;
    return Item::None;
  }
  if (l.power != 1 || (l.last == Item::On && l.copiesLeft)) return Item::On;
  // Leaving an effect: stop it first (the light goes back to white), then the new state
  if ((l.fxHave && l.want[9] != 0x87) || (l.last == Item::FxStop && l.copiesLeft)) return Item::FxStop;
  if (!l.haveState || memcmp(l.have, l.want, sidus::kPayload) || (l.last == Item::State && l.copiesLeft))
    return Item::State;
  return Item::None;
}

bool SidusDriver::due(const Light &l, uint32_t now) const {
  return next(l) != Item::None || (l.refreshDue && now - l.lastSendMs >= tun_.refreshMs);
}

bool SidusDriver::wants() const {
  const uint32_t now = clock_.millis();
  if (holding_ && now - holdStart_ < tun_.retryMs) return false;
  for (const Light &l : lights_)
    if (due(l, now)) return true;
  return false;
}

bool SidusDriver::startNext() {
  if (onAir_ || lights_.empty()) return false;
  const uint32_t now = clock_.millis();
  if (holding_ && now - holdStart_ < tun_.retryMs) return false;
  holding_ = false;
  for (size_t k = 0; k < lights_.size(); k++) {
    Light &l = lights_[(cursor_ + k) % lights_.size()];
    if (!due(l, now)) continue;
    cursor_ = (cursor_ + k + 1) % lights_.size();
    Item it = next(l);
    const bool refresh = it == Item::None;
    if (refresh) it = l.asleep ? Item::Off : Item::State;
    uint8_t p[sidus::kPayload];
    if (it == Item::Off) sidus::power(p, false);
    else if (it == Item::On) sidus::power(p, true);
    else if (it == Item::FxStop) sidus::effectOff(p);
    else memcpy(p, l.want, sidus::kPayload);
    uint8_t adv[31];
    const size_t n = enc_.encode(l.cfg.addr, p, adv);
    AdvParams prm;
    prm.intervalMin = prm.intervalMax = 0x20;
    if (!n || !adv_.start(adv, n, prm)) {
      errors_++;
      if (!n) encodeFails_++;
      else radioFails_++;
      holding_ = true;
      holdStart_ = now;
      return false;
    }
    sends_++;
    onAir_ = true;
    airStart_ = now;
    l.lastSendMs = now;
    if (refresh) {
      l.refreshDue = false;
      return true;
    }
    // A new item gets its copies; a copy uses one up. Not a step on the way: the next one follows.
    if (l.last != it || (it == Item::State && memcmp(l.have, p, sidus::kPayload))) {
      l.last = it;
      l.copiesLeft = tun_.copies > 1 && !(it == Item::State && l.shown != l.target) ? tun_.copies - 1 : 0;
    } else if (l.copiesLeft) {
      l.copiesLeft--;
    }
    if (it == Item::Off) {
      l.power = 0;
    } else if (it == Item::On) {
      l.power = 1;
    } else if (it == Item::FxStop) {
      l.fxHave = false;
      l.haveState = false;  // it's back on white: the state goes again
    } else {
      memcpy(l.have, p, sidus::kPayload);
      l.haveState = true;
      l.fxHave = p[9] == 0x87;
    }
    // Not an effect: sent again, it could start over
    l.refreshDue = next(l) == Item::None && tun_.refreshMs && !l.fxHave;
    return true;
  }
  return false;
}

void SidusDriver::tick() {
  const uint32_t now = clock_.millis();
  for (Light &l : lights_)
    if (l.shown != l.target) step(l, now), show(l);
  if (onAir_ && now - airStart_ >= tun_.airMs) {
    adv_.stop();
    onAir_ = false;
  }
}

DriverStatus SidusDriver::status() const {
  DriverStatus s;
  s.name = "Sidus Mesh";
  s.ready = true;
  s.sends = sends_;
  s.valuesSent = values_;
  s.errors = errors_;
  return s;
}

void RoutingDriver::tick() {
  sidus_.tick();
  mesh_.setPaused(sidus_.onAir() || (sidusTurn_ && sidus_.wants()));
  const uint32_t before = mesh_.status().sends;
  mesh_.tick();
  if (mesh_.status().sends != before) sidusTurn_ = true;
  if (!mesh_.onAir() && !sidus_.onAir() && sidus_.startNext()) sidusTurn_ = false;
}

}  // namespace aether
