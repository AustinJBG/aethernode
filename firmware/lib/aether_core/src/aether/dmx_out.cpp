#include "dmx_out.h"

#include <cstdlib>
#include <cstring>

namespace aether {

bool parseDmxLayout(const std::string &text, std::vector<DmxChannel> &out, std::string &err) {
  std::vector<DmxChannel> l;
  bool control = false;
  size_t i = 0;
  while (i < text.size()) {
    while (i < text.size() && (text[i] == ',' || text[i] == ' ')) i++;
    if (i >= text.size()) break;
    size_t j = i;
    while (j < text.size() && text[j] != ',' && text[j] != ' ') j++;
    std::string t = text.substr(i, j - i);
    for (char &c : t)
      if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    i = j;
    DmxChannel c;
    if (t == "dim" || t == "d" || t == "i" || t == "int") c.kind = DmxCh::Dim;
    else if (t == "fine" || t == "dimfine") c.kind = DmxCh::DimFine;
    else if (t == "r" || t == "red") c.kind = DmxCh::R;
    else if (t == "g" || t == "green") c.kind = DmxCh::G;
    else if (t == "b" || t == "blue") c.kind = DmxCh::B;
    else if (t == "w" || t == "white") c.kind = DmxCh::W;
    else {
      char *end = nullptr;
      const long v = std::strtol(t.c_str(), &end, 10);
      if (t.empty() || *end || v < 0 || v > 255)
        return err = "channel layout: \"" + t + "\" isn't dim, fine, r, g, b, w or a number 0-255", false;
      c.kind = DmxCh::Fixed;
      c.value = static_cast<uint8_t>(v);
    }
    if (c.kind != DmxCh::Fixed && c.kind != DmxCh::DimFine) control = true;
    if (l.size() >= kMaxDmxChannels) return err = "channel layout: at most 32 channels", false;
    l.push_back(c);
  }
  if (l.empty()) return err = "channel layout is empty", false;
  if (!control) return err = "channel layout needs at least one of dim, r, g, b or w", false;
  out = l;
  return true;
}

std::string dmxLayoutText(const std::vector<DmxChannel> &layout) {
  std::string s;
  for (const DmxChannel &c : layout) {
    if (!s.empty()) s += ',';
    switch (c.kind) {
      case DmxCh::Dim: s += "dim"; break;
      case DmxCh::DimFine: s += "fine"; break;
      case DmxCh::R: s += "r"; break;
      case DmxCh::G: s += "g"; break;
      case DmxCh::B: s += "b"; break;
      case DmxCh::W: s += "w"; break;
      case DmxCh::Fixed: s += std::to_string(c.value); break;
    }
  }
  return s;
}

void renderDmx(const std::vector<DmxChannel> &layout, const FixtureValues &v, uint8_t *out) {
  bool hasDim = false;
  for (const DmxChannel &c : layout)
    if (c.kind == DmxCh::Dim) hasDim = true;
  auto col = [&](uint8_t x) -> uint8_t { return hasDim ? x : static_cast<uint8_t>((x * v.dim + 127) / 255); };
  for (size_t i = 0; i < layout.size(); i++) {
    const DmxChannel &c = layout[i];
    switch (c.kind) {
      case DmxCh::Dim: out[i] = v.dim; break;
      case DmxCh::DimFine: out[i] = v.dim; break;  // 16-bit dim of v * 257: the low byte is v too
      case DmxCh::R: out[i] = col(v.r); break;
      case DmxCh::G: out[i] = col(v.g); break;
      case DmxCh::B: out[i] = col(v.b); break;
      case DmxCh::W: out[i] = col(v.w); break;
      case DmxCh::Fixed: out[i] = c.value; break;
    }
  }
}

void DmxUniverse::configure(const std::vector<DmxOutFixture> &fixtures) {
  std::vector<Entry> next;
  for (const DmxOutFixture &f : fixtures) {
    Entry e;
    e.f = f;
    for (const Entry &old : fixtures_)
      if (old.f.lightId == f.lightId) e.v = old.v, e.set = old.set;
    next.push_back(e);
  }
  fixtures_ = next;
  memset(slots_, 0, sizeof(slots_));
  for (const Entry &e : fixtures_) render(e);
  changed_ = true;
}

bool DmxUniverse::handles(uint16_t id) const {
  for (const Entry &e : fixtures_)
    if (e.f.lightId == id) return true;
  return false;
}

void DmxUniverse::render(const Entry &e) {
  if (e.f.address < 1 || e.f.address + e.f.layout.size() - 1 > 512) return;  // validated in config
  uint8_t buf[kMaxDmxChannels];
  if (e.set) {
    renderDmx(e.f.layout, e.v, buf);
  } else {
    // Not controlled yet: fixed channels only
    for (size_t i = 0; i < e.f.layout.size(); i++)
      buf[i] = e.f.layout[i].kind == DmxCh::Fixed ? e.f.layout[i].value : 0;
  }
  memcpy(slots_ + e.f.address - 1, buf, e.f.layout.size());
}

void DmxUniverse::setFixture(uint16_t id, const FixtureValues &values) {
  for (Entry &e : fixtures_)
    if (e.f.lightId == id) {
      e.v = values;
      e.set = true;
      render(e);
      changed_ = true;
      active_ = true;
      sets_++;
      return;
    }
}

bool DmxUniverse::due(uint32_t now, uint32_t minGapMs, uint32_t keepAliveMs) const {
  if (!active_) return false;
  if (frames_ == 0) return true;
  const uint32_t since = now - lastSent_;
  return (changed_ && since >= minGapMs) || since >= keepAliveMs;
}

void DmxUniverse::sent(uint32_t now) {
  lastSent_ = now;
  changed_ = false;
  frames_++;
}

DriverStatus DmxUniverse::status() const {
  DriverStatus s;
  s.name = "DMX";
  s.ready = true;
  s.sends = frames_;
  s.valuesSent = sets_;
  return s;
}

}  // namespace aether
