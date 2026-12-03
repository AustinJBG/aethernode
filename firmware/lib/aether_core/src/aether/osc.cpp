#include "osc.h"

#include <cmath>
#include <cstdlib>
#include <cstring>

namespace aether {

namespace {

size_t pad4(size_t n) { return (n + 3) & ~static_cast<size_t>(3); }

// A NUL-terminated string padded to 4 bytes, at buf[pos]. False if it runs off the end.
bool readStr(const uint8_t *buf, size_t len, size_t &pos, std::string &out) {
  size_t end = pos;
  while (end < len && buf[end]) end++;
  if (end >= len) return false;
  out.assign(reinterpret_cast<const char *>(buf + pos), end - pos);
  pos = pad4(end + 1);
  return pos <= len;
}

uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

bool parseMessage(const uint8_t *buf, size_t len, OscMsg &m) {
  size_t pos = 0;
  if (!len || buf[0] != '/') return false;
  if (!readStr(buf, len, pos, m.address)) return false;
  m.args.clear();
  if (pos >= len) return true;  // no type tag string: no arguments
  std::string tags;
  if (!readStr(buf, len, pos, tags) || tags.empty() || tags[0] != ',') return false;
  for (size_t k = 1; k < tags.size(); k++) {
    OscArg a;
    a.type = tags[k];
    switch (a.type) {
      case 'i':
        if (pos + 4 > len) return false;
        a.i = static_cast<int32_t>(be32(buf + pos));
        pos += 4;
        break;
      case 'f': {
        if (pos + 4 > len) return false;
        const uint32_t u = be32(buf + pos);
        std::memcpy(&a.f, &u, 4);
        pos += 4;
        break;
      }
      case 's':
        if (!readStr(buf, len, pos, a.s)) return false;
        break;
      case 'T': case 'F': case 'N': case 'I':
        break;
      default:
        return false;  // a type we don't read (blob, double, ...): we can't find the rest
    }
    m.args.push_back(a);
  }
  return true;
}

bool parseAny(const uint8_t *buf, size_t len, std::vector<OscMsg> &out, int depth) {
  if (depth > 4) return false;
  if (len >= 16 && std::memcmp(buf, "#bundle", 8) == 0) {
    size_t pos = 16;  // "#bundle\0" + time tag
    while (pos + 4 <= len) {
      const uint32_t n = be32(buf + pos);
      pos += 4;
      if (n > len - pos || n % 4) return false;
      if (!parseAny(buf + pos, n, out, depth + 1)) return false;
      pos += n;
    }
    return pos == len;
  }
  OscMsg m;
  if (!parseMessage(buf, len, m)) return false;
  out.push_back(m);
  return true;
}

std::vector<std::string> split(const std::string &addr) {
  std::vector<std::string> p;
  size_t i = 0;
  while (i < addr.size()) {
    if (addr[i] == '/') {
      i++;
      continue;
    }
    const size_t j = addr.find('/', i);
    p.push_back(addr.substr(i, j == std::string::npos ? std::string::npos : j - i));
    if (j == std::string::npos) break;
    i = j;
  }
  return p;
}

// A number from an argument; never NaN or infinite (A-131: a NaN level or fade reached lround)
bool number(const OscArg &a, float &out) {
  if (a.type == 'f') return out = a.f, std::isfinite(out);
  if (a.type == 'i') return out = static_cast<float>(a.i), true;
  if (a.type == 'T') return out = 1, true;
  if (a.type == 'F') return out = 0, true;
  if (a.type == 's' && !a.s.empty()) {
    char *e = nullptr;
    out = std::strtof(a.s.c_str(), &e);
    return e && !*e && std::isfinite(out);
  }
  return false;
}

// float 0-1, int 0-255
bool level(const OscArg &a, uint8_t &out) {
  float x;
  if (!number(a, x)) return false;
  if (a.type == 'f' || a.type == 's') x *= 255;
  out = static_cast<uint8_t>(std::lround(x < 0 ? 0 : x > 255 ? 255 : x));
  return true;
}

bool fadeArg(const OscMsg &m, size_t at, int32_t &ms) {
  if (m.args.size() <= at) return true;
  float s;
  if (!number(m.args[at], s) || s < 0 || s > 600) return false;
  ms = static_cast<int32_t>(std::lround(s * 1000));
  return true;
}

bool posInt(const std::string &s, int &n) {
  if (s.empty() || s.size() > 5) return false;
  for (char c : s)
    if (c < '0' || c > '9') return false;
  n = std::atoi(s.c_str());
  return n > 0;
}

}  // namespace

bool parseOscPacket(const uint8_t *buf, size_t len, std::vector<OscMsg> &out) {
  out.clear();
  return len >= 4 && len % 4 == 0 && parseAny(buf, len, out, 0);
}

bool oscToAction(const OscMsg &m, OscAction &a, std::string &err) {
  using K = OscAction::Kind;
  a = OscAction();
  std::vector<std::string> p = split(m.address);
  if (!p.empty() && p[0] == "aether") p.erase(p.begin());
  if (p.empty()) return err = "empty address", false;
  const std::string &head = p[0];
  float x;

  if (head == "list") {
    int l = 0;
    if (p.size() < 3 || !posInt(p[1], l) || l > 8) return err = "list: /list/<1-8>/go, /back or /cue/<n>/go", false;
    p.erase(p.begin(), p.begin() + 2);
    if (p[0] != "cue") p.insert(p.begin(), "cue");  // /list/2/go is /cue/go on list 2
    OscMsg m2;
    m2.args = m.args;
    for (const std::string &x : p) m2.address += "/" + x;
    if (!oscToAction(m2, a, err)) return false;
    if (a.kind != K::CueGo && a.kind != K::CueGoTo && a.kind != K::CueBack && a.kind != K::ListRelease)
      return err = "list: go, back, release or cue", false;
    a.list = static_cast<uint8_t>(l);
    return true;
  }
  if (head == "cue") {
    if (p.size() == 2 && p[1] == "go") {
      if (m.args.empty()) return a.kind = K::CueGo, true;
      if (!number(m.args[0], x) || x < 1 || x > 99999) return err = "/cue/go takes a cue number", false;
      a.kind = K::CueGoTo, a.n = static_cast<int>(x);
      return true;
    }
    if (p.size() == 2 && p[1] == "back") return a.kind = K::CueBack, true;
    if (p.size() == 2 && p[1] == "release") {  // the cuelist's lights fade out and are let go
      a.kind = K::ListRelease;
      if (!fadeArg(m, 0, a.fadeMs)) return err = "fade must be 0-600 s", false;
      return true;
    }
    if (p.size() == 3 && p[2] == "go" && posInt(p[1], a.n)) return a.kind = K::CueGoTo, true;
    return err = "cue: /cue/go, /cue/back, /cue/release or /cue/<n>/go", false;
  }
  if (head == "look" || head == "scene") {
    // (A-131: the number was cut to 16 bits by the caller: /look/65537/go ran look 1)
    if (p.size() == 3 && p[2] == "go" && posInt(p[1], a.n) && a.n <= 65535) {
      a.kind = K::LookGo;
      if (!fadeArg(m, 0, a.fadeMs)) return err = "fade must be 0-600 s", false;
      return true;
    }
    if (p.size() == 3 && p[2] == "release" && posInt(p[1], a.n) && a.n <= 65535) {
      a.kind = K::LookRelease;
      if (!fadeArg(m, 0, a.fadeMs)) return err = "fade must be 0-600 s", false;
      return true;
    }
    return err = "look: /look/<1-65535>/go or /release [fade]", false;
  }
  if (head == "master" && p.size() == 1) {
    if (m.args.empty() || !level(m.args[0], a.level)) return err = "/master takes a level", false;
    return a.kind = K::Master, true;
  }
  if (head == "group") {
    // (A-131: /group/257/master dimmed group 1)
    if (p.size() == 3 && p[2] == "master" && posInt(p[1], a.n) && a.n <= 255 && !m.args.empty() &&
        level(m.args[0], a.level))
      return a.kind = K::GroupMaster, true;
    return err = "group: /group/<1-255>/master <level>", false;
  }
  if (head == "blackout" && p.size() == 1) {
    a.kind = K::Blackout;
    a.level = 1;
    if (!m.args.empty()) {
      if (!number(m.args[0], x)) return err = "/blackout takes 0 or 1", false;
      a.level = x >= 0.5f;
    }
    return true;
  }
  if (head == "release" && p.size() == 1) return a.kind = K::Release, true;
  if (head == "effect" && p.size() == 2 && p[1] == "stop") return a.kind = K::EffectStop, true;
  if (head == "light") {
    if (p.size() != 3 || p[1].empty()) return err = "light: /light/<target>/<channel> <level>", false;
    a.kind = K::Light;
    a.target = p[1];
    const std::string &ch = p[2];
    if (ch == "rgb") {
      if (m.args.size() < 3) return err = "/rgb takes r g b", false;
      for (int k = 0; k < 3; k++)
        if (!level(m.args[k], a.v[1 + k])) return err = "/rgb takes r g b", false;
      a.has[1] = a.has[2] = a.has[3] = true;
      if (!fadeArg(m, 3, a.fadeMs)) return err = "fade must be 0-600 s", false;
      return true;
    }
    static const char *const names[5][2] = {{"dim", "intensity"}, {"red", "r"}, {"green", "g"}, {"blue", "b"}, {"white", "w"}};
    for (int k = 0; k < 5; k++)
      if (ch == names[k][0] || ch == names[k][1]) {
        if (m.args.empty() || !level(m.args[0], a.v[k])) return err = "/" + ch + " takes a level", false;
        a.has[k] = true;
        if (!fadeArg(m, 1, a.fadeMs)) return err = "fade must be 0-600 s", false;
        return true;
      }
    return err = "light channel: dim, red, green, blue, white or rgb", false;
  }
  return err = "unknown address " + m.address, false;
}

}  // namespace aether
