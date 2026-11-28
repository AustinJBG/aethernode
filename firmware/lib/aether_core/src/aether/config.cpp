#include "config.h"

#include <ArduinoJson.h>

#include <algorithm>
#include <cstdio>

namespace aether {

namespace {

bool parseHexKey(const std::string &s, uint8_t out[4]) {
  if (s.size() != 8) return false;
  for (size_t i = 0; i < 4; i++) {
    unsigned v = 0;
    for (size_t j = 0; j < 2; j++) {
      const char c = s[i * 2 + j];
      v <<= 4;
      if (c >= '0' && c <= '9') v |= static_cast<unsigned>(c - '0');
      else if (c >= 'a' && c <= 'f') v |= static_cast<unsigned>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') v |= static_cast<unsigned>(c - 'A' + 10);
      else return false;
    }
    out[i] = static_cast<uint8_t>(v);
  }
  return true;
}

std::string hexKey(const uint8_t k[4]) {
  char b[9];
  snprintf(b, sizeof(b), "%02X%02X%02X%02X", k[0], k[1], k[2], k[3]);
  return b;
}

bool parsePersonality(const std::string &s, Personality &p) {
  if (s == "5ch") p = Personality::Ch5;
  else if (s == "4ch") p = Personality::Ch4;
  else if (s == "1ch") p = Personality::Ch1;
  else return false;
  return true;
}

bool validHostName(const std::string &n) {
  if (n.empty() || n.size() > 32 || n.front() == '-' || n.back() == '-') return false;
  for (char c : n)
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
  return true;
}

bool validWpa(const std::string &p) { return p.size() >= 8 && p.size() <= 63; }

// Reads an optional field of type T into `dst`. Present with the wrong type -> error.
template <typename T, typename D>
bool readField(JsonObjectConst o, const char *key, D &dst, std::string &err) {
  JsonVariantConst v = o[key];
  if (v.isNull()) return true;
  if (!v.is<T>()) {
    err = std::string("wrong type for ") + key;
    return false;
  }
  dst = static_cast<D>(v.as<T>());
  return true;
}

// Unsigned number field with a range check (JSON numbers arrive as signed or floating).
template <typename D>
bool readUint(JsonObjectConst o, const char *key, D &dst, long lo, long hi, std::string &err) {
  JsonVariantConst v = o[key];
  if (v.isNull()) return true;
  if (!v.is<long>()) {
    err = std::string("wrong type for ") + key;
    return false;
  }
  const long n = v.as<long>();
  if (n < lo || n > hi) {
    err = std::string(key) + " must be " + std::to_string(lo) + "-" + std::to_string(hi);
    return false;
  }
  dst = static_cast<D>(n);
  return true;
}

}  // namespace

const char *personalityName(Personality p) {
  switch (p) {
    case Personality::Ch4: return "4ch";
    case Personality::Ch1: return "1ch";
    default: return "5ch";
  }
}

std::string configToJson(const NodeConfig &c, bool includeSecrets) {
  JsonDocument d;
  d["schemaVersion"] = 1;
  d["name"] = c.name;
  d["wifiSsid"] = c.wifiSsid;
  d["forceAp"] = c.forceAp;
  d["apFallbackS"] = c.apFallbackS;
  d["universe"] = c.universe;
  d["startAddress"] = c.startAddress;
  d["sacn"] = c.sacn;
  d["artnet"] = c.artnet;
  d["multicast"] = c.multicast;
  d["osc"] = c.osc;
  d["oscPort"] = c.oscPort;
  d["tz"] = c.tz;
  d["ntp"] = c.ntp;
  d["localPriority"] = c.localPriority;
  d["sendMs"] = c.sendMs;
  d["dmxOut"] = c.dmxOut;
  d["dmxUniverse"] = c.dmxUniverse;
  d["dmxDest"] = c.dmxDest;
  d["dmxPriority"] = c.dmxPriority;
  d["pairGroup"] = c.pairGroup;
  if (includeSecrets) {
    d["wifiPass"] = c.wifiPass;
    d["apPass"] = c.apPass;
    d["adminPass"] = c.adminPass;
    d["apiToken"] = c.apiToken;
    if (c.hasMeshKey) d["meshKey"] = hexKey(c.meshKey);
  } else {
    d["wifiPassSet"] = !c.wifiPass.empty();
    d["adminPassSet"] = !c.adminPass.empty();
    d["meshKeySet"] = c.hasMeshKey;
  }
  JsonArray fx = d["fixtures"].to<JsonArray>();
  for (const FixtureConfig &f : c.fixtures) {
    JsonObject o = fx.add<JsonObject>();
    o["id"] = f.lightId;
    o["address"] = f.address;
    o["personality"] = personalityName(f.personality);
    o["name"] = f.name;
    if (!f.bulb.empty()) o["bulb"] = f.bulb;
    o["white"] = f.whiteRgb ? "rgbonly" : "auto";
    JsonArray t = o["rgbWhite"].to<JsonArray>();
    for (uint8_t c : f.rgbWhite) t.add(c);
    if (f.dmx) {
      o["type"] = "dmx";
      o["outAddress"] = f.outAddress;
      o["layout"] = dmxLayoutText(f.layout);
    }
  }
  JsonArray gs = d["groups"].to<JsonArray>();
  for (const GroupConfig &g : c.groups) {
    JsonObject o = gs.add<JsonObject>();
    o["id"] = g.id;
    o["name"] = g.name;
    JsonArray l = o["lights"].to<JsonArray>();
    for (uint8_t id : g.lights) l.add(id);
  }
  std::string out;
  serializeJson(d, out);
  return out;
}

bool validateConfig(const NodeConfig &c, std::string &err) {
  if (!validHostName(c.name)) return err = "name: 1-32 characters, a-z, 0-9 and -", false;
  if (c.wifiSsid.size() > 32) return err = "Wi-Fi name is longer than 32 characters", false;
  if (!c.wifiPass.empty() && !validWpa(c.wifiPass)) return err = "Wi-Fi password: 8-63 characters", false;
  if (!validWpa(c.apPass)) return err = "access point password: 8-63 characters", false;
  if (c.adminPass.size() > 64) return err = "admin password is longer than 64 characters", false;
  if (c.apiToken.size() > 64) return err = "API token is longer than 64 characters", false;
  if (c.tz.empty() || c.tz.size() > 63) return err = "time zone: 1-63 characters (a POSIX TZ string)", false;
  if (c.ntp.empty() || c.ntp.size() > 63) return err = "time server: 1-63 characters", false;
  if (c.universe < 1 || c.universe > 63999) return err = "universe must be 1-63999", false;
  if (c.startAddress < 1 || c.startAddress > 512) return err = "start address must be 1-512", false;
  if (c.apFallbackS < 5 || c.apFallbackS > 600) return err = "access point fallback must be 5-600 s", false;
  if (c.localPriority < 1 || c.localPriority > 200) return err = "local priority must be 1-200", false;
  if (c.sendMs < 20 || c.sendMs > 100) return err = "send time must be 20-100 ms", false;
  if (c.pairGroup < 1) return err = "pair group must be 1-255", false;
  if (c.dmxOut != "off" && c.dmxOut != "sacn" && c.dmxOut != "artnet") return err = "DMX output must be off, sacn or artnet", false;
  if (c.dmxUniverse < 1 || c.dmxUniverse > 63999) return err = "DMX output universe must be 1-63999", false;
  if (c.dmxOut != "off" && c.dmxUniverse == c.universe)
    return err = "DMX output universe must differ from the input universe (it would loop back)", false;
  {
    uint8_t ip[4];
    if (!c.dmxDest.empty() && !parseIpv4(c.dmxDest, ip)) return err = "DMX output destination must be blank or an IPv4 address", false;
  }
  if (c.dmxPriority < 1 || c.dmxPriority > 200) return err = "DMX output priority must be 1-200", false;
  {
    std::vector<std::pair<uint16_t, uint16_t>> used;
    for (const FixtureConfig &f : c.fixtures) {
      if (!f.dmx) continue;
      const std::string who = "light " + std::to_string(f.lightId);
      if (f.layout.empty() || f.layout.size() > kMaxDmxChannels) return err = who + ": channel layout needs 1-32 channels", false;
      const uint16_t last = static_cast<uint16_t>(f.outAddress + f.layout.size() - 1);
      if (f.outAddress < 1 || last > 512) return err = who + ": output address doesn't fit the universe", false;
      for (const auto &u : used)
        if (f.outAddress <= u.second && last >= u.first) return err = who + ": output channels overlap another DMX light", false;
      used.push_back({f.outAddress, last});
    }
  }
  if (c.groups.size() > kMaxGroups) return err = "at most " + std::to_string(kMaxGroups) + " groups", false;
  for (size_t i = 0; i < c.groups.size(); i++) {
    const GroupConfig &g = c.groups[i];
    if (g.id == 0) return err = "group ID must be 1-255", false;
    if (g.name.empty() || g.name.size() > 32) return err = "group name: 1-32 characters", false;
    for (size_t j = 0; j < i; j++)
      if (c.groups[j].id == g.id) return err = "group " + std::to_string(g.id) + " is listed twice", false;
  }
  Patch p;
  for (const FixtureConfig &f : c.fixtures) {
    if (f.lightId == 0) return err = "light ID must be 1-255", false;
    if (f.name.size() > 32) return err = "light name is longer than 32 characters", false;
    const uint16_t fp = footprint(f.personality);
    if (f.address < 1 || f.address + fp - 1 > 512)
      return err = "light " + std::to_string(f.lightId) + ": address doesn't fit the universe", false;
    PatchedFixture pf;
    pf.lightId = f.lightId;
    pf.universe = c.universe;
    pf.address = f.address;
    pf.personality = f.personality;
    if (!p.add(pf))
      return err = "light " + std::to_string(f.lightId) + ": listed twice or overlaps another light's channels", false;
  }
  return true;
}

bool applyConfigJson(const std::string &json, NodeConfig &cfg, std::string &err) {
  JsonDocument d;
  if (deserializeJson(d, json) != DeserializationError::Ok || !d.is<JsonObjectConst>()) {
    err = "not valid JSON";
    return false;
  }
  JsonObjectConst o = d.as<JsonObjectConst>();
  NodeConfig n = cfg;
  std::string s;

  if (!readField<const char *>(o, "name", n.name, err)) return false;
  const std::string oldSsid = n.wifiSsid;
  if (!readField<const char *>(o, "wifiSsid", n.wifiSsid, err)) return false;
  if (!readField<bool>(o, "forceAp", n.forceAp, err)) return false;
  if (!readUint(o, "apFallbackS", n.apFallbackS, 5, 600, err)) return false;
  if (!readUint(o, "universe", n.universe, 1, 63999, err)) return false;
  if (!readUint(o, "startAddress", n.startAddress, 1, 512, err)) return false;
  if (!readField<bool>(o, "sacn", n.sacn, err)) return false;
  if (!readField<bool>(o, "artnet", n.artnet, err)) return false;
  if (!readField<bool>(o, "multicast", n.multicast, err)) return false;
  if (!readField<bool>(o, "osc", n.osc, err)) return false;
  if (!readUint(o, "oscPort", n.oscPort, 1024, 65535, err)) return false;
  if (!readField<const char *>(o, "tz", n.tz, err)) return false;
  if (!readField<const char *>(o, "ntp", n.ntp, err)) return false;
  if (!readUint(o, "pairGroup", n.pairGroup, 1, 255, err)) return false;
  if (!readUint(o, "localPriority", n.localPriority, 1, 200, err)) return false;
  if (!readUint(o, "sendMs", n.sendMs, 20, 100, err)) return false;
  if (!readField<const char *>(o, "dmxOut", n.dmxOut, err)) return false;
  if (!readUint(o, "dmxUniverse", n.dmxUniverse, 1, 63999, err)) return false;
  if (!readField<const char *>(o, "dmxDest", n.dmxDest, err)) return false;
  if (!readUint(o, "dmxPriority", n.dmxPriority, 1, 200, err)) return false;

  // Write-only secrets: blank means "keep". A new Wi-Fi network takes the password given with it,
  // blank included (an open network).
  s.clear();
  if (!readField<const char *>(o, "wifiPass", s, err)) return false;
  if (!s.empty() || n.wifiSsid != oldSsid) n.wifiPass = s;
  s.clear();
  if (!readField<const char *>(o, "apPass", s, err)) return false;
  if (!s.empty()) n.apPass = s;
  s.clear();
  if (!readField<const char *>(o, "adminPass", s, err)) return false;
  if (!s.empty()) n.adminPass = s;
  s.clear();
  if (!readField<const char *>(o, "apiToken", s, err)) return false;
  if (!s.empty()) n.apiToken = s;
  if (o["clearAdminPass"].is<bool>() && o["clearAdminPass"].as<bool>()) n.adminPass.clear();
  s.clear();
  if (!readField<const char *>(o, "meshKey", s, err)) return false;
  if (!s.empty()) {
    if (!parseHexKey(s, n.meshKey)) return err = "mesh key must be 8 hex characters", false;
    n.hasMeshKey = true;
  }

  JsonVariantConst fx = o["fixtures"];
  if (!fx.isNull()) {
    if (!fx.is<JsonArrayConst>()) return err = "fixtures must be a list", false;
    n.fixtures.clear();
    for (JsonVariantConst e : fx.as<JsonArrayConst>()) {
      if (!e.is<JsonObjectConst>()) return err = "each fixture must be an object", false;
      JsonObjectConst fo = e.as<JsonObjectConst>();
      FixtureConfig f;
      if (!fo["id"].is<long>()) return err = "fixture needs an id", false;
      if (!readUint(fo, "id", f.lightId, 1, 255, err)) return false;
      if (!readUint(fo, "address", f.address, 1, 512, err)) return false;
      std::string pers = "5ch";
      if (!readField<const char *>(fo, "personality", pers, err)) return false;
      if (!parsePersonality(pers, f.personality)) return err = "personality must be 5ch, 4ch or 1ch", false;
      if (!readField<const char *>(fo, "name", f.name, err)) return false;
      // The bulb code comes from pairing: a list sent back without it keeps it
      for (const FixtureConfig &old : cfg.fixtures)
        if (old.lightId == f.lightId) {
          f.bulb = old.bulb, f.whiteRgb = old.whiteRgb;
          for (int k = 0; k < 3; k++) f.rgbWhite[k] = old.rgbWhite[k];
        }
      // "rgb" and "leds" are 0.2.0's first values: both become auto
      std::string white = f.whiteRgb ? "rgbonly" : "auto";
      if (!readField<const char *>(fo, "white", white, err)) return false;
      if (white != "auto" && white != "rgbonly" && white != "rgb" && white != "leds")
        return err = "white must be auto or rgbonly", false;
      f.whiteRgb = white == "rgbonly";
      JsonVariantConst tw = fo["rgbWhite"];
      if (!tw.isNull()) {
        JsonArrayConst ta = tw.as<JsonArrayConst>();
        if (!tw.is<JsonArrayConst>() || ta.size() != 3) return err = "rgbWhite must be [r, g, b]", false;
        for (size_t k = 0; k < 3; k++) {
          if (!ta[k].is<long>() || ta[k].as<long>() < 0 || ta[k].as<long>() > 255) return err = "rgbWhite values must be 0-255", false;
          f.rgbWhite[k] = static_cast<uint8_t>(ta[k].as<long>());
        }
      }
      if (!readField<const char *>(fo, "bulb", f.bulb, err)) return false;
      if (f.bulb.size() > 32) return err = "bulb code is too long", false;
      std::string type = "mesh";
      if (!readField<const char *>(fo, "type", type, err)) return false;
      if (type != "mesh" && type != "dmx") return err = "light type must be mesh or dmx", false;
      f.dmx = type == "dmx";
      if (f.dmx) {
        if (!readUint(fo, "outAddress", f.outAddress, 1, 512, err)) return false;
        std::string lay = "dim,r,g,b";
        if (!readField<const char *>(fo, "layout", lay, err)) return false;
        if (!parseDmxLayout(lay, f.layout, err)) return err = "light " + std::to_string(f.lightId) + ": " + err, false;
      }
      n.fixtures.push_back(f);
    }
  }

  JsonVariantConst gs = o["groups"];
  if (!gs.isNull()) {
    if (!gs.is<JsonArrayConst>()) return err = "groups must be a list", false;
    n.groups.clear();
    for (JsonVariantConst e : gs.as<JsonArrayConst>()) {
      if (!e.is<JsonObjectConst>()) return err = "each group must be an object", false;
      JsonObjectConst go = e.as<JsonObjectConst>();
      GroupConfig g;
      if (!go["id"].is<long>()) return err = "group needs an id", false;
      if (!readUint(go, "id", g.id, 1, 255, err)) return false;
      if (!readField<const char *>(go, "name", g.name, err)) return false;
      JsonVariantConst ls = go["lights"];
      if (!ls.isNull() && !ls.is<JsonArrayConst>()) return err = "group lights must be a list", false;
      for (JsonVariantConst l : ls.as<JsonArrayConst>()) {
        if (!l.is<long>() || l.as<long>() < 1 || l.as<long>() > 255) return err = "group lights must be light IDs 1-255", false;
        const uint8_t id = static_cast<uint8_t>(l.as<long>());
        if (std::find(g.lights.begin(), g.lights.end(), id) == g.lights.end()) g.lights.push_back(id);
      }
      n.groups.push_back(g);
    }
  }
  // A group only holds lights that are patched (a removed light leaves its groups)
  for (GroupConfig &g : n.groups)
    g.lights.erase(std::remove_if(g.lights.begin(), g.lights.end(),
                                  [&](uint8_t id) {
                                    return std::none_of(n.fixtures.begin(), n.fixtures.end(),
                                                        [&](const FixtureConfig &f) { return f.lightId == id; });
                                  }),
                   g.lights.end());

  if (!validateConfig(n, err)) return false;
  cfg = n;
  return true;
}

const GroupConfig *findGroup(const NodeConfig &cfg, uint8_t id) {
  for (const GroupConfig &g : cfg.groups)
    if (g.id == id) return &g;
  return nullptr;
}

bool networkChanged(const NodeConfig &a, const NodeConfig &b) {
  return a.name != b.name || a.wifiSsid != b.wifiSsid || a.wifiPass != b.wifiPass || a.apPass != b.apPass ||
         a.forceAp != b.forceAp || a.apFallbackS != b.apFallbackS || a.multicast != b.multicast || a.osc != b.osc || a.oscPort != b.oscPort ||
         a.universe != b.universe || a.sacn != b.sacn || a.artnet != b.artnet;
}

uint16_t nextFreeAddress(const NodeConfig &cfg, Personality p) {
  const uint16_t fp = footprint(p);
  // Lowest gap at or after the start address that fits
  std::vector<std::pair<uint16_t, uint16_t>> used;  // [first, last]
  for (const FixtureConfig &f : cfg.fixtures)
    used.push_back({f.address, static_cast<uint16_t>(f.address + footprint(f.personality) - 1)});
  std::sort(used.begin(), used.end());
  uint16_t a = cfg.startAddress;
  for (const auto &u : used) {
    if (u.second < a) continue;
    if (u.first >= a + fp) break;  // fits before this one
    a = static_cast<uint16_t>(u.second + 1);
  }
  return a + fp - 1 <= 512 ? a : 0;
}

bool addLight(NodeConfig &cfg, uint8_t lightId) {
  if (lightId == 0) return false;
  for (const FixtureConfig &f : cfg.fixtures)
    if (f.lightId == lightId) return true;
  const uint16_t a = nextFreeAddress(cfg);
  if (a == 0) return false;
  FixtureConfig f;
  f.lightId = lightId;
  f.address = a;
  f.name = "Light " + std::to_string(lightId);
  cfg.fixtures.push_back(f);
  return true;
}

bool removeLight(NodeConfig &cfg, uint8_t lightId) {
  auto it = std::find_if(cfg.fixtures.begin(), cfg.fixtures.end(),
                         [&](const FixtureConfig &f) { return f.lightId == lightId; });
  if (it == cfg.fixtures.end()) return false;
  cfg.fixtures.erase(it);
  for (GroupConfig &g : cfg.groups) g.lights.erase(std::remove(g.lights.begin(), g.lights.end(), lightId), g.lights.end());
  return true;
}

std::vector<uint8_t> lightIds(const NodeConfig &cfg) {
  std::vector<uint8_t> ids;
  for (const FixtureConfig &f : cfg.fixtures) ids.push_back(f.lightId);
  return ids;
}

std::vector<DmxOutFixture> dmxFixtures(const NodeConfig &cfg) {
  std::vector<DmxOutFixture> out;
  for (const FixtureConfig &f : cfg.fixtures)
    if (f.dmx) out.push_back(DmxOutFixture{f.lightId, f.outAddress, f.layout});
  return out;
}

uint16_t nextFreeOutAddress(const NodeConfig &cfg, size_t channels) {
  if (channels < 1 || channels > 512) return 0;
  std::vector<std::pair<uint16_t, uint16_t>> used;
  for (const FixtureConfig &f : cfg.fixtures)
    if (f.dmx) used.push_back({f.outAddress, static_cast<uint16_t>(f.outAddress + f.layout.size() - 1)});
  std::sort(used.begin(), used.end());
  uint16_t a = 1;
  for (const auto &u : used) {
    if (u.second < a) continue;
    if (u.first >= a + channels) break;
    a = static_cast<uint16_t>(u.second + 1);
  }
  return a + channels - 1 <= 512 ? a : 0;
}

uint8_t freeLightId(const NodeConfig &cfg) {
  for (int id = 1; id <= 255; id++)
    if (std::none_of(cfg.fixtures.begin(), cfg.fixtures.end(), [&](const FixtureConfig &f) { return f.lightId == id; }))
      return static_cast<uint8_t>(id);
  return 0;
}

bool parseIpv4(const std::string &s, uint8_t out[4]) {
  int part = 0, val = -1;
  for (size_t i = 0; i <= s.size(); i++) {
    const char c = i < s.size() ? s[i] : '.';
    if (c >= '0' && c <= '9') {
      val = (val < 0 ? 0 : val) * 10 + (c - '0');
      if (val > 255) return false;
    } else if (c == '.') {
      if (val < 0 || part > 3) return false;
      out[part++] = static_cast<uint8_t>(val);
      val = -1;
    } else {
      return false;
    }
  }
  return part == 4;
}

void buildPatch(const NodeConfig &cfg, Patch &patch) {
  patch.clear();
  for (const FixtureConfig &f : cfg.fixtures) {
    PatchedFixture pf;
    pf.lightId = f.lightId;
    pf.universe = cfg.universe;
    pf.address = f.address;
    pf.personality = f.personality;
    patch.add(pf);  // validated on the way in
  }
}

void resetNetwork(NodeConfig &cfg) {
  const NodeConfig d;
  cfg.wifiSsid = d.wifiSsid;
  cfg.wifiPass = d.wifiPass;
  cfg.apPass = d.apPass;
  cfg.adminPass = d.adminPass;
  cfg.forceAp = d.forceAp;
  cfg.apFallbackS = d.apFallbackS;
}

}  // namespace aether
