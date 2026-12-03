#include "capacity.h"

namespace aether {
namespace capacity {

namespace {
size_t kb(size_t bytes) { return (bytes + 1023) / 1024; }
}  // namespace

size_t jsonString(const std::string &s) {
  size_t n = 2;
  for (const char ch : s) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if (c == '"' || c == '\\' || c == '\b' || c == '\f' || c == '\n' || c == '\r' || c == '\t') n += 2;
    else if (c < 0x20) n += 6;  // \u00XX
    else n += 1;
  }
  return n;
}

// {"id":255,"address":512,"personality":"5ch","name":…,"white":"rgbonly","rgbWhite":[255,255,255]},
// and when they're there: "bulb":…, "sentBy":"…12…", "speed":255, and an Aputure light's
// "type":"aputure","meshAddr":65535,"elements":255,"kelvin":10000,"colour":"rgb","devKey":"…32…"
// and "pos":[255,255]
size_t fixtureBytes(const FixtureConfig &f) {
  size_t n = kFixtureFixed + jsonString(f.name);
  if (!f.bulb.empty()) n += kFixtureBulb + jsonString(f.bulb);
  if (f.sentBy) n += kFixtureSentBy;
  if (f.speed != 255) n += kFixtureSpeed;
  if (f.placed) n += kFixturePos;  // ,"pos":[255,255]
  if (f.aputure) n += kFixtureAputure;
  return n;
}

// {"id":255,"name":…,"lights":[255,…]},
size_t groupBytes(const GroupConfig &g) { return kGroupFixed + jsonString(g.name) + kGroupLight * g.lights.size(); }

size_t settingsBytes(const NodeConfig &c) {
  size_t n = kSettingsFixed;
  for (const std::string *s : {&c.name, &c.wifiSsid, &c.wifiPass, &c.apPass, &c.staticIp, &c.staticMask, &c.staticGateway,
                               &c.staticDns, &c.tz, &c.ntp, &c.otaFeed, &c.adminPass, &c.apiToken, &c.clusterApPass,
                               &c.clusterName})
    n += jsonString(*s);
  n += 4 * c.sidusUsed.size();
  for (const FixtureConfig &f : c.fixtures) n += fixtureBytes(f);
  for (const GroupConfig &g : c.groups) n += groupBytes(g);
  return n;
}

// [id,dim,r,g,b,w], then ct and gm, then the effect and its rate: each value up to 3 digits and a comma
size_t sceneLightBytes(const SceneLight &l) {
  const size_t values = l.v.fx ? 10 : (l.v.ct || l.v.gm) ? 8 : 6;
  return 4 * values + 2;
}

// {"id":999,"name":…,"fade":<12>,"curve":"linear","lights":[…]},
size_t sceneBytes(const Scene &s) {
  size_t n = kSceneFixed + jsonString(s.name);
  for (const SceneLight &l : s.lights) n += sceneLightBytes(l);
  return n;
}

// {"scene":65535,"name":…,"fade":<12>,"delay":<12>,"follow":false,"followWait":<12>},
size_t cueBytes(const Cue &c) { return kCueFixed + jsonString(c.name); }

// {"id":255,"name":…,"cues":[…]},
size_t listBytes(const CueList &l) {
  size_t n = kListFixed + jsonString(l.name);
  for (const Cue &c : l.cues) n += cueBytes(c);
  return n;
}

// {"on":false,"name":…,"time":"23:59","days":127,"do":"release","look":65535,"fade":<12>,
//  "list":255,"cue":65535},
size_t eventBytes(const ScheduleEvent &e) { return kEventFixed + jsonString(e.name); }

// {"powerUpScene":65535,"scenes":[…],"schedule":[…],"lists":[…]}
size_t showBytes(const Show &s) {
  size_t n = kShowFixed;
  for (const Scene &x : s.scenes) n += sceneBytes(x);
  for (const ScheduleEvent &e : s.schedule) n += eventBytes(e);
  for (const CueList &l : s.lists) n += listBytes(l);
  return n;
}

bool memoryFor(size_t bytes, const Memory &mem, size_t extra) {
  if (!mem.known()) return true;
  return mem.largestBlock >= bytes + 1024 && mem.freeHeap >= bytes * kMemoryFactor + kMemorySpare + extra;
}

bool mayGrow(const char *what, size_t was, size_t now, size_t max, const Memory &mem, std::string &why, size_t alsoHeld,
             size_t extra) {
  if (now <= was) return true;
  const std::string w = what;
  if (now > max) {
    why = "The " + w + " " + (w == "show" ? "is" : "are") + " full: " + (w == "show" ? "it" : "they") + " would be " +
          std::to_string(kb(now)) + " KB, and a node keeps at most " + std::to_string(max / 1024) + " KB of " + w + ". " +
          (w == "show" ? "Delete looks, cues or schedule events you no longer need, or record looks with fewer lights."
                       : "Remove lights or groups you no longer use.");
    return false;
  }
  if (!memoryFor(now + alsoHeld, mem, extra)) {
    const size_t need = (now + alsoHeld) * kMemoryFactor + kMemorySpare + extra;
    why = "Not enough free memory on this node for bigger " + w + ": reading " + (alsoHeld ? "the settings and show" : "it") +
          " back would need about " + std::to_string(kb(need)) + " KB free, and " + std::to_string(mem.freeHeap / 1024) +
          " KB are. Nothing was changed.";
    return false;
  }
  return true;
}

bool roomForLight(const NodeConfig &c, const Memory &mem, std::string &why, size_t alsoHeld) {
  const size_t was = settingsBytes(c);
  return mayGrow("settings", was, was + kLightMax, kSettingsMax, mem, why, alsoHeld, kLightRam);
}

}  // namespace capacity
}  // namespace aether
