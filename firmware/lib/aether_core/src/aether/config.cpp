#include "config.h"

#include "cluster_net.h"

#include "json_alloc.h"
#include "net_policy.h"

#include "ota_feed.h"

#include <ArduinoJson.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>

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

bool parseHex(const std::string &s, uint8_t *out, size_t n) {
  if (s.size() != n * 2) return false;
  for (size_t i = 0; i < n * 2; i++) {
    const char c = s[i];
    unsigned v;
    if (c >= '0' && c <= '9') v = static_cast<unsigned>(c - '0');
    else if (c >= 'a' && c <= 'f') v = static_cast<unsigned>(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') v = static_cast<unsigned>(c - 'A' + 10);
    else return false;
    out[i / 2] = static_cast<uint8_t>(i % 2 ? (out[i / 2] | v) : (v << 4));
  }
  return true;
}

std::string toHex(const uint8_t *p, size_t n) {
  std::string s;
  char b[3];
  for (size_t i = 0; i < n; i++) {
    snprintf(b, sizeof(b), "%02x", p[i]);
    s += b;
  }
  return s;
}

bool parsePersonality(const std::string &s, Personality &p) {
  if (s == "5ch") p = Personality::Ch5;
  else if (s == "4ch") p = Personality::Ch4;
  else if (s == "1ch") p = Personality::Ch1;
  else if (s == "7ch") p = Personality::Ch7;
  else if (s == "9ch") p = Personality::Ch9;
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
    case Personality::Ch7: return "7ch";
    case Personality::Ch9: return "9ch";
    default: return "5ch";
  }
}

static void fixtureToJson(const FixtureConfig &f, JsonObject o, bool includeSecrets) {
  o["id"] = f.lightId;
  o["address"] = f.address;
  o["personality"] = personalityName(f.personality);
  o["name"] = f.name;
  if (!f.bulb.empty()) o["bulb"] = f.bulb;
  if (f.sentBy) {
    char sb[16];
    snprintf(sb, sizeof(sb), "%012llx", static_cast<unsigned long long>(f.sentBy));
    o["sentBy"] = sb;
  }
  if (f.speed != 255) o["speed"] = f.speed;
  if (f.placed) {
    JsonArray p = o["pos"].to<JsonArray>();
    p.add(f.x), p.add(f.y);
  }
  o["white"] = f.whiteRgb ? "rgbonly" : "auto";
  JsonArray t = o["rgbWhite"].to<JsonArray>();
  for (uint8_t c : f.rgbWhite) t.add(c);
  if (f.aputure) {
    o["type"] = "aputure";
    o["meshAddr"] = f.meshAddr;
    o["elements"] = f.elements;
    o["kelvin"] = f.kelvin;
    o["colour"] = f.sidusRgb ? "rgb" : "hsi";
    if (includeSecrets) o["devKey"] = toHex(f.devKey, 16);
  }
}

std::string configToJson(const NodeConfig &c, bool includeSecrets) {
  JsonDocument d(jsonAllocator());
  d["schemaVersion"] = 1;
  d["name"] = c.name;
  d["wifiSsid"] = c.wifiSsid;
  d["forceAp"] = c.forceAp;
  d["lockPage"] = c.lockPage;
  d["apFallbackS"] = c.apFallbackS;
  d["staticIp"] = c.staticIp;
  d["staticMask"] = c.staticMask;
  d["staticGateway"] = c.staticGateway;
  d["staticDns"] = c.staticDns;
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
  d["bulbBusyMs"] = c.bulbBusyMs;
  d["bulbGapMs"] = c.bulbGapMs;
  d["bulbGroupSend"] = c.bulbGroupSend;
  d["bulbGroupKind"] = c.bulbGroupKind;
  d["bulbGroupAddr"] = c.bulbGroupAddr;
  d["aputureSpeed"] = c.aputureSpeed;
  d["bulbSpeed"] = c.bulbSpeed;
  d["otaFeed"] = c.otaFeed;
  d["otaAutoCheck"] = c.otaAutoCheck;
  d["pairGroup"] = c.pairGroup;
  d["sidusAddr"] = c.sidusAddr;
  if (!c.sidusUsed.empty()) {
    JsonArray r = d["sidusUsed"].to<JsonArray>();
    for (uint8_t a : c.sidusUsed) r.add(a);
  }
  d["clusterName"] = c.clusterName;
  d["clusterChannel"] = c.clusterChannel;
  d["clusterPriority"] = c.clusterPriority;
  d["clusterPeers"] = c.clusterPeers;
  if (includeSecrets && !c.clusterName.empty()) d["clusterKey"] = toHex(c.clusterKey, 16);
  if (includeSecrets && c.hasSidusKeys) {
    d["sidusNetKey"] = toHex(c.sidusNetKey, 16);
    d["sidusAppKey"] = toHex(c.sidusAppKey, 16);
    d["sidusIv"] = c.sidusIv;
  }
  if (includeSecrets) {
    d["wifiPass"] = c.wifiPass;
    d["apPass"] = c.apPass;
    d["adminPass"] = c.adminPass;
    if (c.adminPassCleared) d["adminPassCleared"] = true;
    d["apiToken"] = c.apiToken;
    if (c.hasMeshKey) d["meshKey"] = hexKey(c.meshKey);
    d["clusterApPass"] = c.clusterApPass;  // (always: "" tells the cluster it's the one from the key)
  } else {
    d["wifiPassSet"] = !c.wifiPass.empty();
    d["adminPassSet"] = !c.adminPass.empty();
    d["meshKeySet"] = c.hasMeshKey;
    d["clusterApPassSet"] = !c.clusterApPass.empty();
    d["sidusKeysSet"] = c.hasSidusKeys;
  }
  JsonArray fx = d["fixtures"].to<JsonArray>();
  for (const FixtureConfig &f : c.fixtures) fixtureToJson(f, fx.add<JsonObject>(), includeSecrets);
  JsonArray gs = d["groups"].to<JsonArray>();
  for (const GroupConfig &g : c.groups) {
    JsonObject o = gs.add<JsonObject>();
    o["id"] = g.id;
    o["name"] = g.name;
    JsonArray l = o["lights"].to<JsonArray>();
    for (uint8_t id : g.lights) l.add(id);
  }
  return jsonText(d);  // "": out of memory (part of the settings would be missing, or no room for the text)
}

bool validateConfig(const NodeConfig &c, std::string &err) {
  if (!validHostName(c.name)) return err = "name: 1-32 characters, a-z, 0-9 and -", false;
  if (c.wifiSsid.size() > 32) return err = "Wi-Fi name is longer than 32 characters", false;
  if (!c.wifiPass.empty() && !validWpa(c.wifiPass)) return err = "Wi-Fi password: 8-63 characters", false;
  if (!validWpa(c.apPass)) return err = "access point password: 8-63 characters", false;
  if (!c.clusterApPass.empty() && !validWpa(c.clusterApPass))
    return err = "cluster access point password: 8-63 characters", false;
  if (c.adminPass.size() > 64) return err = "admin password is longer than 64 characters", false;
  if (c.apiToken.size() > 64) return err = "API token is longer than 64 characters", false;
  if (c.tz.empty() || c.tz.size() > 63) return err = "time zone: 1-63 characters (a POSIX TZ string)", false;
  if (c.ntp.empty() || c.ntp.size() > 63) return err = "time server: 1-63 characters", false;
  if (c.universe < 1 || c.universe > 63999) return err = "universe must be 1-63999", false;
  if (c.startAddress < 1 || c.startAddress > 512) return err = "start address must be 1-512", false;
  if (c.apFallbackS < 5 || c.apFallbackS > 600) return err = "access point fallback must be 5-600 s", false;
  if (!net_policy::validStatic(c.staticIp, c.staticMask, c.staticGateway, c.staticDns, err)) return false;
  if (c.localPriority < 1 || c.localPriority > 200) return err = "local priority must be 1-200", false;
  if (c.sendMs < 20 || c.sendMs > 100) return err = "send time must be 20-100 ms", false;
  if (c.bulbBusyMs && (c.bulbBusyMs < 5 || c.bulbBusyMs > 100))
    return err = "send time while several bulbs change must be 0 (the normal one) or 5-100 ms", false;
  if (c.bulbGapMs < 1 || c.bulbGapMs > 20) return err = "gap while several bulbs change must be 1-20 ms", false;
  if (c.bulbGroupKind > 15) return err = "group send kind must be 0-15", false;
  if (!c.otaFeed.empty() && !ota_feed::validUrl(c.otaFeed))
    return err = "update feed: an https:// address (at most 255 characters), or empty", false;
  if (c.pairGroup < 1) return err = "pair group must be 1-255", false;
  if (c.groups.size() > kMaxGroups) return err = "at most " + std::to_string(kMaxGroups) + " groups", false;
  for (size_t i = 0; i < c.groups.size(); i++) {
    const GroupConfig &g = c.groups[i];
    if (g.id == 0) return err = "group ID must be 1-255", false;
    if (g.name.empty() || g.name.size() > 32) return err = "group name: 1-32 characters", false;
    for (size_t j = 0; j < i; j++)
      if (c.groups[j].id == g.id) return err = "group " + std::to_string(g.id) + " is listed twice", false;
  }
  if (c.sidusAddr < 1 || c.sidusAddr > 0x00FF) return err = "Sidus node address must be 1-255", false;
  if (c.clusterName.size() > 32) return err = "cluster name: at most 32 characters", false;
  if (c.clusterChannel < 1 || c.clusterChannel > 13) return err = "cluster channel must be 1-13", false;
  {
    std::vector<uint32_t> peers;
    if (c.clusterPeers.size() > 200 || !cluster_net::parsePeers(c.clusterPeers, peers))
      return err = "cluster peers: IPv4 addresses separated by commas (at most 200 characters)", false;
  }
  if (!c.clusterName.empty() &&
      std::all_of(c.clusterKey, c.clusterKey + 16, [](uint8_t b) { return b == 0; }))
    return err = "a cluster needs its key", false;
  Patch p;
  for (size_t i = 0; i < c.fixtures.size(); i++) {
    const FixtureConfig &f = c.fixtures[i];
    if (!f.aputure) continue;
    const std::string who = "light " + std::to_string(f.lightId);
    if (!c.hasSidusKeys) return err = who + ": an Aputure light needs the node's Sidus keys", false;
    if (f.kelvin < 2000 || f.kelvin > 10000) return err = who + ": colour temperature must be 2000-10000 K", false;
    if (f.elements < 1 || f.meshAddr < 1 || f.meshAddr + f.elements - 1 > 0x7FFF)
      return err = who + ": Sidus address out of range", false;
    if (f.meshAddr <= c.sidusAddr && c.sidusAddr < f.meshAddr + f.elements)
      return err = who + ": Sidus address clashes with the node's own", false;
    for (size_t j = 0; j < i; j++) {
      const FixtureConfig &g = c.fixtures[j];
      if (g.aputure && f.meshAddr < g.meshAddr + g.elements && g.meshAddr < f.meshAddr + f.elements)
        return err = who + ": Sidus address clashes with light " + std::to_string(g.lightId), false;
    }
  }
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

// One light of a "fixtures" list: 1, or 0 to leave it out (an old DMX light), or -1 with err.
// What pairing gave (the bulb code, an Aputure light's mesh details) is kept from cfg's light of
// the same ID when the object leaves it out.
static int parseFixture(JsonObjectConst fo, const NodeConfig &cfg, FixtureConfig &f, std::string &err) {
  // 0.9.0-0.9.1 had DMX lights ("type": "dmx"); the node drives BR Mesh only now, so a
  // backup or stored settings with them load without them
  if (fo["type"].is<const char *>() && std::string(fo["type"].as<const char *>()) == "dmx") return 0;
  f = FixtureConfig();
  if (!fo["id"].is<long>()) return err = "fixture needs an id", -1;
  std::string type = "mesh";
  if (!readField<const char *>(fo, "type", type, err)) return -1;
  if (type != "mesh" && type != "aputure") return err = "light type must be mesh or aputure", -1;
  if (!readUint(fo, "id", f.lightId, 1, 255, err)) return -1;
  if (!readUint(fo, "address", f.address, 1, 512, err)) return -1;
  std::string pers = "5ch";
  if (!readField<const char *>(fo, "personality", pers, err)) return -1;
  if (!parsePersonality(pers, f.personality)) return err = "personality must be 5ch, 4ch, 1ch, 7ch or 9ch", -1;
  if (!readField<const char *>(fo, "name", f.name, err)) return -1;
  if (!readUint(fo, "speed", f.speed, 0, 255, err)) return -1;
  if (f.speed > 100 && f.speed != 255) return err = "a light's speed must be 0-100 (or 255, its type's default)", -1;
  // The bulb code and an Aputure light's mesh details come from pairing: a list sent back
  // without them keeps them
  for (const FixtureConfig &old : cfg.fixtures)
    if (old.lightId == f.lightId) {
      f.bulb = old.bulb, f.whiteRgb = old.whiteRgb, f.sentBy = old.sentBy;
      f.placed = old.placed, f.x = old.x, f.y = old.y;
      for (int k = 0; k < 3; k++) f.rgbWhite[k] = old.rgbWhite[k];
      if (old.aputure && type == "aputure") {
        f.meshAddr = old.meshAddr, f.elements = old.elements, f.kelvin = old.kelvin;
        f.sidusRgb = old.sidusRgb;
        for (int k = 0; k < 16; k++) f.devKey[k] = old.devKey[k];
      }
    }
  f.aputure = type == "aputure";
  if (f.aputure) {
    if (!readUint(fo, "meshAddr", f.meshAddr, 1, 0x7FFF, err)) return -1;
    if (!readUint(fo, "elements", f.elements, 1, 32, err)) return -1;
    if (!readUint(fo, "kelvin", f.kelvin, 2000, 10000, err)) return -1;
    std::string colour = f.sidusRgb ? "rgb" : "hsi";
    if (!readField<const char *>(fo, "colour", colour, err)) return -1;
    if (colour != "hsi" && colour != "rgb") return err = "an Aputure light's colour must be hsi or rgb", -1;
    f.sidusRgb = colour == "rgb";
    std::string dk;
    if (!readField<const char *>(fo, "devKey", dk, err)) return -1;
    if (!dk.empty() && !parseHex(dk, f.devKey, 16)) return err = "device key must be 32 hex characters", -1;
    if (!f.meshAddr) return err = "light " + std::to_string(f.lightId) + ": an Aputure light needs its Sidus address", -1;
  }
  // "rgb" and "leds" are 0.2.0's first values: both become auto
  std::string white = f.whiteRgb ? "rgbonly" : "auto";
  if (!readField<const char *>(fo, "white", white, err)) return -1;
  if (white != "auto" && white != "rgbonly" && white != "rgb" && white != "leds")
    return err = "white must be auto or rgbonly", -1;
  f.whiteRgb = white == "rgbonly";
  JsonVariantConst tw = fo["rgbWhite"];
  if (!tw.isNull()) {
    JsonArrayConst ta = tw.as<JsonArrayConst>();
    if (!tw.is<JsonArrayConst>() || ta.size() != 3) return err = "rgbWhite must be [r, g, b]", -1;
    for (size_t k = 0; k < 3; k++) {
      if (!ta[k].is<long>() || ta[k].as<long>() < 0 || ta[k].as<long>() > 255) return err = "rgbWhite values must be 0-255", -1;
      f.rgbWhite[k] = static_cast<uint8_t>(ta[k].as<long>());
    }
  }
  if (!readField<const char *>(fo, "bulb", f.bulb, err)) return -1;
  // Its place on the map: [x, y], 0-255 each; [] takes it off (back to the page's grid); left out:
  // kept. Firmware from before 0.33.0 reads past it (an unknown key) and keeps the light.
  JsonVariantConst pv = fo["pos"];
  if (!pv.isNull()) {
    JsonArrayConst pa = pv.as<JsonArrayConst>();
    if (!pv.is<JsonArrayConst>() || (pa.size() != 0 && pa.size() != 2)) return err = "pos must be [x, y] or []", -1;
    for (size_t k = 0; k < pa.size(); k++)
      if (!pa[k].is<long>() || pa[k].as<long>() < 0 || pa[k].as<long>() > 255) return err = "pos values must be 0-255", -1;
    f.placed = pa.size() == 2;
    f.x = f.placed ? static_cast<uint8_t>(pa[0].as<long>()) : 0;
    f.y = f.placed ? static_cast<uint8_t>(pa[1].as<long>()) : 0;
  }
  {
    std::string sb;
    if (!readField<const char *>(fo, "sentBy", sb, err)) return -1;
    if (sb.size() > 12) return err = "sentBy: a node ID (12 hex characters) or empty", -1;
    char *end = nullptr;
    // left out: kept (from the light as it was); "" = the leader
    if (!fo["sentBy"].isNull()) f.sentBy = sb.empty() ? 0 : strtoull(sb.c_str(), &end, 16);
    if (!sb.empty() && *end) return err = "sentBy: a node ID (12 hex characters) or empty", -1;
  }
  if (f.bulb.size() > 32) return err = "bulb code is too long", -1;
  return 1;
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
  if (!readField<bool>(o, "lockPage", n.lockPage, err)) return false;
  if (!readUint(o, "apFallbackS", n.apFallbackS, 5, 600, err)) return false;
  if (!readField<const char *>(o, "staticIp", n.staticIp, err) || !readField<const char *>(o, "staticMask", n.staticMask, err) ||
      !readField<const char *>(o, "staticGateway", n.staticGateway, err) || !readField<const char *>(o, "staticDns", n.staticDns, err))
    return false;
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
  if (!readUint(o, "bulbBusyMs", n.bulbBusyMs, 0, 100, err)) return false;
  if (!readUint(o, "bulbGapMs", n.bulbGapMs, 1, 20, err)) return false;
  if (!readField<bool>(o, "bulbGroupSend", n.bulbGroupSend, err)) return false;
  if (!readUint(o, "bulbGroupKind", n.bulbGroupKind, 0, 15, err)) return false;
  if (!readUint(o, "bulbGroupAddr", n.bulbGroupAddr, 0, 255, err)) return false;
  if (!readUint(o, "aputureSpeed", n.aputureSpeed, 0, 100, err)) return false;
  if (!readUint(o, "bulbSpeed", n.bulbSpeed, 0, 100, err)) return false;
  if (!readField<const char *>(o, "otaFeed", n.otaFeed, err)) return false;
  if (!readField<bool>(o, "otaAutoCheck", n.otaAutoCheck, err)) return false;
  if (!readUint(o, "sidusAddr", n.sidusAddr, 1, 0x00FF, err)) return false;
  if (o["sidusUsed"].is<JsonArrayConst>()) {
    // Added to what's here, never replaced: two members can each add one at the same moment,
    // and the settings of whichever saved last mustn't bring the other's back into use
    for (JsonVariantConst v : o["sidusUsed"].as<JsonArrayConst>()) {
      if (!v.is<long>() || v.as<long>() < 1 || v.as<long>() > 255) return err = "sidusUsed: addresses 1-255", false;
      useSidusAddr(n, static_cast<uint16_t>(v.as<long>()));
    }
  }
  if (!readField<const char *>(o, "clusterName", n.clusterName, err)) return false;
  if (!readUint(o, "clusterChannel", n.clusterChannel, 1, 13, err)) return false;
  if (!readUint(o, "clusterPriority", n.clusterPriority, 0, 255, err)) return false;
  if (!readField<const char *>(o, "clusterPeers", n.clusterPeers, err)) return false;
  s.clear();
  if (!readField<const char *>(o, "clusterKey", s, err)) return false;
  if (!s.empty() && !parseHex(s, n.clusterKey, 16)) return err = "cluster key must be 32 hex characters", false;
  if (n.clusterName.empty()) std::fill(n.clusterKey, n.clusterKey + 16, 0);
  // Sidus keys: only from a backup (the node makes them); given as a pair
  {
    std::string nk, ak;
    if (!readField<const char *>(o, "sidusNetKey", nk, err)) return false;
    if (!readField<const char *>(o, "sidusAppKey", ak, err)) return false;
    if (!nk.empty() || !ak.empty()) {
      if (!parseHex(nk, n.sidusNetKey, 16) || !parseHex(ak, n.sidusAppKey, 16))
        return err = "Sidus keys must be 32 hex characters each", false;
      n.hasSidusKeys = true;
      n.sidusIv = 0;
      if (!readUint(o, "sidusIv", n.sidusIv, 0, 0x7FFFFFFFL, err)) return false;
    }
  }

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
  if (!s.empty()) n.adminPass = s, n.adminPassCleared = false;
  if (o["adminPassCleared"].is<bool>()) n.adminPassCleared = o["adminPassCleared"].as<bool>() && n.adminPass.empty();
  s.clear();
  if (!readField<const char *>(o, "apiToken", s, err)) return false;
  if (!s.empty()) n.apiToken = s;
  if (o["clearAdminPass"].is<bool>() && o["clearAdminPass"].as<bool>()) n.adminPass.clear(), n.adminPassCleared = true;
  s.clear();
  if (!readField<const char *>(o, "clusterApPass", s, err)) return false;
  if (!s.empty()) n.clusterApPass = s;
  if (o["clearClusterApPass"].is<bool>() && o["clearClusterApPass"].as<bool>()) n.clusterApPass.clear();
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
      FixtureConfig f;
      const int r = parseFixture(e.as<JsonObjectConst>(), cfg, f, err);
      if (r < 0) return false;
      if (r == 0) continue;
      n.fixtures.push_back(f);
    }
  }

  // One light at a time (0.21.0): only the lights named change, from the settings as they are
  // here. The page used to send its whole cached list for every edit, so a list read before
  // bulbs were paired, or on a member not yet in step, deleted the lights it didn't have (A-95).
  JsonVariantConst le = o["lightEdits"];
  if (!le.isNull()) {
    if (!le.is<JsonArrayConst>()) return err = "lightEdits must be a list", false;
    for (JsonVariantConst e : le.as<JsonArrayConst>()) {
      if (!e.is<JsonObjectConst>() || !e["id"].is<long>()) return err = "each light edit needs an id", false;
      const long id = e["id"].as<long>();
      auto it = std::find_if(n.fixtures.begin(), n.fixtures.end(), [&](const FixtureConfig &x) { return x.lightId == id; });
      if (it == n.fixtures.end()) return err = "no light " + std::to_string(id), false;
      JsonDocument one;
      JsonObject m = one.to<JsonObject>();
      fixtureToJson(*it, m, true);
      for (JsonPairConst kv : e.as<JsonObjectConst>()) m[kv.key()] = kv.value();
      if (one.overflowed()) return err = "not enough free memory just now: try again", false;
      FixtureConfig edited;
      if (parseFixture(m, n, edited, err) < 1) return false;
      *it = edited;
    }
  }
  JsonVariantConst rl = o["removeLights"];
  if (!rl.isNull()) {
    if (!rl.is<JsonArrayConst>()) return err = "removeLights must be a list of light IDs", false;
    for (JsonVariantConst v : rl.as<JsonArrayConst>()) {
      if (!v.is<long>()) return err = "removeLights must be a list of light IDs", false;
      const long id = v.as<long>();
      if (id >= 1 && id <= 255) removeLight(n, static_cast<uint8_t>(id));  // (one already gone is fine)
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

const char *const kPerNodeFields[] = {"name", "wifiSsid", "wifiPass", "apPass",
                                      // (the admin password and API token are the cluster's: a member
                                      // with none of its own could rewrite everyone's lights and show)
                                      "forceAp", "apFallbackS", "staticIp", "staticMask", "staticGateway", "staticDns", "sidusAddr", "clusterName", "clusterKey",
                                      "clusterChannel", "clusterPriority", "clusterPeers", "clearAdminPass", "clearClusterApPass",
                                      // inputs and sources: a member's own, so a change can't cut
                                      // another node off what it's listening to. (The time zone is
                                      // the cluster's: the leader runs the schedule, and with a zone
                                      // per node its times moved with whoever led.)
                                      "universe", "startAddress", "sacn", "artnet", "multicast", "osc",
                                      "oscPort", "localPriority", "ntp", nullptr};

std::string sharedConfigJson(const NodeConfig &cfg) {
  const std::string all = configToJson(cfg, true);
  if (all.empty()) return "";
  JsonDocument d(jsonAllocator());
  if (deserializeJson(d, all) != DeserializationError::Ok) return "";
  for (const char *const *k = kPerNodeFields; *k; k++) d.remove(*k);
  return jsonText(d);
}

bool applySharedConfigJson(const std::string &json, NodeConfig &cfg, std::string &err, bool *more) {
  JsonDocument d;
  if (deserializeJson(d, json) != DeserializationError::Ok || !d.is<JsonObjectConst>()) {
    err = "not valid JSON";
    return false;
  }
  for (const char *const *k = kPerNodeFields; *k; k++) d.remove(*k);
  std::string clean;
  serializeJson(d, clean);
  // A shared Sidus mesh: this node's own address has to stay clear of the lights'
  NodeConfig n = cfg;
  if (!applyConfigJson(clean, n, err)) {
    if (err.find("the node's own") == std::string::npos) return false;
    // the lights use our Sidus address: move it out of their way
    std::string e2;
    for (uint16_t a = 1; a <= 0xFF; a++) {
      n = cfg;
      n.sidusAddr = a;
      if (applyConfigJson(clean, n, e2)) break;
      if (a == 0xFF) return false;
    }
  }
  // The cluster's one login is taken as it is, "no password" included (applyConfigJson leaves a
  // secret alone when it's blank). A sender from before 0.19.15 doesn't send it: ours stays.
  bool keptOurs = false;
  if (d["adminPass"].is<const char *>()) {
    const std::string theirs = d["adminPass"].as<const char *>();
    const bool cleared = d["adminPassCleared"].is<bool>() && d["adminPassCleared"].as<bool>();
    if (theirs.empty() && !cleared && !cfg.adminPass.empty()) {
      // They have none and nobody removed one: ours stays, and goes out to the cluster
      n.adminPass = cfg.adminPass;
      n.adminPassCleared = false;
      keptOurs = true;
    } else {
      n.adminPass = theirs;
      n.adminPassCleared = theirs.empty() && cleared;
    }
  }
  // The cluster's access-point password is taken as it is, "" (the one from the key) included. A
  // sender from before 0.21.0 doesn't send it: ours stays.
  if (d["clusterApPass"].is<const char *>()) {
    const std::string theirs = d["clusterApPass"].as<const char *>();
    if (theirs.empty() || validWpa(theirs)) n.clusterApPass = theirs;
  }
  if (more) {
    *more = false;
    for (uint8_t a : n.sidusUsed) {
      bool theirs = false;
      for (JsonVariantConst v : d["sidusUsed"].as<JsonArrayConst>()) theirs = theirs || v.as<long>() == a;
      if (!theirs) *more = true;
    }
    if (keptOurs) *more = true;
  }
  cfg = n;
  return true;
}

bool adoptable(const NodeConfig &cfg, bool hasShow, bool onNetwork) {
  return cfg.wifiSsid.empty() && cfg.clusterName.empty() && !onNetwork && cfg.adminPass.empty() && !hasShow;
}

const GroupConfig *findGroup(const NodeConfig &cfg, uint8_t id) {
  for (const GroupConfig &g : cfg.groups)
    if (g.id == id) return &g;
  return nullptr;
}

bool networkChanged(const NodeConfig &a, const NodeConfig &b) {
  return a.name != b.name || a.wifiSsid != b.wifiSsid || a.wifiPass != b.wifiPass || a.apPass != b.apPass ||
         a.forceAp != b.forceAp || a.apFallbackS != b.apFallbackS || a.staticIp != b.staticIp || a.staticMask != b.staticMask ||
         a.staticGateway != b.staticGateway || a.staticDns != b.staticDns || a.multicast != b.multicast || a.osc != b.osc || a.oscPort != b.oscPort ||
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

uint8_t freeLightId(const NodeConfig &cfg) {
  for (int id = 1; id <= 255; id++)
    if (std::none_of(cfg.fixtures.begin(), cfg.fixtures.end(), [&](const FixtureConfig &f) { return f.lightId == id; }))
      return static_cast<uint8_t>(id);
  return 0;
}

bool handsOverNode(const NodeConfig &a, const NodeConfig &b) {
  return a.adminPass != b.adminPass || a.apiToken != b.apiToken || a.apPass != b.apPass || a.clusterApPass != b.clusterApPass ||
         a.clusterName != b.clusterName ||
         memcmp(a.clusterKey, b.clusterKey, sizeof(a.clusterKey)) != 0 || a.clusterChannel != b.clusterChannel || a.otaFeed != b.otaFeed;
}

uint16_t freshSidusAddr(const NodeConfig &cfg, const std::vector<uint16_t> &inUse) {
  for (uint16_t a = 1; a <= 0xFF; a++) {
    bool taken = a == cfg.sidusAddr;
    for (uint8_t r : cfg.sidusUsed) taken = taken || r == a;
    for (uint16_t u : inUse) taken = taken || u == a;
    for (const FixtureConfig &f : cfg.fixtures) taken = taken || (f.aputure && f.meshAddr <= a && a < f.meshAddr + f.elements);
    if (!taken) return a;
  }
  return 0;
}

bool useSidusAddr(NodeConfig &cfg, uint16_t addr) {
  if (addr < 1 || addr > 255) return false;
  auto it = cfg.sidusUsed.begin();
  while (it != cfg.sidusUsed.end() && *it < addr) ++it;
  if (it != cfg.sidusUsed.end() && *it == addr) return false;
  cfg.sidusUsed.insert(it, static_cast<uint8_t>(addr));
  return true;
}

void keepSidusUsed(const NodeConfig &current, NodeConfig &restored) {
  if (!current.hasSidusKeys || !restored.hasSidusKeys || memcmp(current.sidusNetKey, restored.sidusNetKey, sizeof(current.sidusNetKey)) != 0) return;
  for (uint8_t a : current.sidusUsed) useSidusAddr(restored, a);
  useSidusAddr(restored, current.sidusAddr);
}

uint16_t nextSidusAddress(const NodeConfig &cfg) {
  uint32_t a = 0x0100;
  for (const FixtureConfig &f : cfg.fixtures)
    if (f.aputure && f.meshAddr + f.elements > a) a = f.meshAddr + f.elements;
  return a <= 0x7FFF ? static_cast<uint16_t>(a) : 0;
}

uint8_t addAputureLight(NodeConfig &cfg, uint16_t meshAddr, uint8_t elements, const uint8_t devKey[16],
                        const std::string &uuidHex) {
  const uint8_t id = freeLightId(cfg);
  const uint16_t a = nextFreeAddress(cfg);
  if (!id || !a) return 0;
  FixtureConfig f;
  f.lightId = id;
  f.address = a;
  f.name = "Aputure " + std::to_string(id);
  f.aputure = true;
  f.meshAddr = meshAddr;
  f.elements = elements ? elements : 1;
  for (int k = 0; k < 16; k++) f.devKey[k] = devKey[k];
  f.bulb = uuidHex.substr(0, 32);
  cfg.fixtures.push_back(f);
  return id;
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
  cfg.lockPage = d.lockPage;  // (a lock with no password to open it)
  cfg.forceAp = d.forceAp;
  cfg.apFallbackS = d.apFallbackS;
  cfg.staticIp.clear(), cfg.staticMask.clear(), cfg.staticGateway.clear(), cfg.staticDns.clear();  // (a wrong one is how a node gets lost)
  cfg.clusterName.clear();
  std::fill(cfg.clusterKey, cfg.clusterKey + 16, 0);
  cfg.clusterApPass.clear();
  // The API token goes with the passwords (the node makes a new one when it starts): whoever had
  // the old one could otherwise go on using it after a new admin password was set
  cfg.apiToken.clear();
}

}  // namespace aether
