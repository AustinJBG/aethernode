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

void cct(uint8_t o[kPayload], uint16_t kelvin, uint16_t v, int gm) {
  memset(o, 0, kPayload);
  int t = (kelvin + 5) / 10;
  t = t < 80 ? 80 : t > 2000 ? 2000 : t;
  int g = gm + 10;
  g = g < 0 ? 0 : g > 20 ? 20 : g;
  setBits(o, 62, 10, clampV(v));
  setBits(o, 52, 10, static_cast<uint32_t>(t));
  setBits(o, 45, 7, static_cast<uint32_t>(g));
  if (kelvin > 10000) setBits(o, 42, 1, 1);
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

bool render(const FixtureValues &v, uint16_t kelvin, bool rgbOnly, uint8_t out[kPayload]) {
  if (!v.dim) return false;
  // dim x level (both 0-255) -> 0-1000, at least 0.1% when anything is lit
  auto scale = [&](unsigned level) {
    const unsigned x = (v.dim * level * 1000u + 32512u) / 65025u;
    return static_cast<uint16_t>(x ? x : 1);
  };
  const bool noColour = !v.r && !v.g && !v.b;
  if (noColour && !v.w) return false;  // nothing lit
  const uint16_t k = v.ct ? ctKelvin(v.ct) : kelvin;
  if (noColour || (v.r == v.g && v.g == v.b)) {  // white: W, or equal R, G and B, add up
    const unsigned level = std::min(255u, static_cast<unsigned>(v.r) + v.w);
    if (rgbOnly) hsi(out, 0, 0, scale(level));
    else cct(out, k, scale(level), gmTint(v.gm));
    return true;
  }
  // A colour (W lifts all three, which pales it), as hue, saturation and intensity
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
  const int sat = static_cast<int>(std::lround(100.0 * d / mx));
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
    const bool rerender = old && l.set && (old->cfg.kelvin != c.kelvin || old->cfg.rgbOnly != c.rgbOnly);
    l.cfg = c;
    if (rerender) {
      l.wantOn = sidus::render(l.vals, c.kelvin, c.rgbOnly, l.want);
      l.refreshDue = false;
    }
    next.push_back(l);
  }
  lights_ = next;
  if (cursor_ >= lights_.size()) cursor_ = 0;
}

void SidusDriver::setFixture(uint16_t id, const FixtureValues &v) {
  Light *l = find(id);
  if (!l) return;
  uint8_t p[sidus::kPayload] = {0};
  const bool on = sidus::render(v, l->cfg.kelvin, l->cfg.rgbOnly, p);
  if (l->set && on == l->wantOn && (!on || !memcmp(p, l->want, sidus::kPayload))) return;
  l->set = true;
  l->vals = v;
  l->wantOn = on;
  memcpy(l->want, p, sidus::kPayload);
  l->refreshDue = false;
  values_++;
}

SidusDriver::Item SidusDriver::next(const Light &l) const {
  if (!l.set) return Item::None;
  if (!l.wantOn) {
    if (l.power != 0 || (l.last == Item::Off && l.copiesLeft)) return Item::Off;
    return Item::None;
  }
  if (l.power != 1 || (l.last == Item::On && l.copiesLeft)) return Item::On;
  if (!l.haveState || memcmp(l.have, l.want, sidus::kPayload) || (l.last == Item::State && l.copiesLeft))
    return Item::State;
  return Item::None;
}

bool SidusDriver::due(const Light &l, uint32_t now) const {
  return next(l) != Item::None || (l.refreshDue && now - l.lastSendMs >= tun_.refreshMs);
}

bool SidusDriver::wants() const {
  const uint32_t now = clock_.millis();
  for (const Light &l : lights_)
    if (due(l, now)) return true;
  return false;
}

bool SidusDriver::startNext() {
  if (onAir_ || lights_.empty()) return false;
  const uint32_t now = clock_.millis();
  for (size_t k = 0; k < lights_.size(); k++) {
    Light &l = lights_[(cursor_ + k) % lights_.size()];
    if (!due(l, now)) continue;
    cursor_ = (cursor_ + k + 1) % lights_.size();
    Item it = next(l);
    const bool refresh = it == Item::None;
    if (refresh) it = l.wantOn ? Item::State : Item::Off;
    uint8_t p[sidus::kPayload];
    if (it == Item::Off) sidus::power(p, false);
    else if (it == Item::On) sidus::power(p, true);
    else memcpy(p, l.want, sidus::kPayload);
    uint8_t adv[31];
    const size_t n = enc_.encode(l.cfg.addr, p, adv);
    AdvParams prm;
    prm.intervalMin = prm.intervalMax = 0x20;
    if (!n || !adv_.start(adv, n, prm)) {
      errors_++;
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
    // A new item gets its copies; a copy uses one up
    if (l.last != it || (it == Item::State && memcmp(l.have, p, sidus::kPayload))) {
      l.last = it;
      l.copiesLeft = tun_.copies > 1 ? tun_.copies - 1 : 0;
    } else if (l.copiesLeft) {
      l.copiesLeft--;
    }
    if (it == Item::Off) l.power = 0;
    else if (it == Item::On) l.power = 1;
    else {
      memcpy(l.have, p, sidus::kPayload);
      l.haveState = true;
    }
    l.refreshDue = next(l) == Item::None && tun_.refreshMs;
    return true;
  }
  return false;
}

void SidusDriver::tick() {
  if (onAir_ && clock_.millis() - airStart_ >= tun_.airMs) {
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
