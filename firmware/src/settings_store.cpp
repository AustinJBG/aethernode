#include "settings_store.h"

#include <Arduino.h>
#include <Preferences.h>

#include <string>

namespace aether {

static const char *kNamespace = "aether";
static const char *kKey = "cfg";
static const char *kBadKey = "cfgbad";  // settings this firmware couldn't read, kept when they're replaced

bool SettingsStore::load(NodeConfig &cfg, bool &corrupt) {
  corrupt = false;
  Preferences p;
  if (!p.begin(kNamespace, true)) return false;  // namespace doesn't exist yet: first boot
  const size_t n = p.getBytesLength(kKey);
  if (n == 0) {
    p.end();
    return false;
  }
  std::string json(n, '\0');
  p.getBytes(kKey, &json[0], n);
  p.end();

  NodeConfig c;
  std::string err;
  if (!applyConfigJson(json, c, err)) {
    corrupt = true;
    unreadable_ = true;
    Serial.printf("WARN stored settings can't be read (%s): kept as they are, nothing is saved over them\n", err.c_str());
    return false;
  }
  cfg = c;
  return true;
}

bool SettingsStore::saveNow(const NodeConfig &cfg) {
  if (unreadable_) return false;
  const std::string json = configToJson(cfg, true);
  bool ok = !json.empty();  // "": no memory to write them out in full, and half isn't saved
  if (ok) {
    Preferences p;
    ok = p.begin(kNamespace, false);
    if (ok) ok = p.putBytes(kKey, json.data(), json.size()) == json.size();
    p.end();
  }
  if (ok) {
    t_.saved();
  } else {
    if (!t_.failures()) Serial.printf("WARN settings not saved (%s): trying again in 30 s\n", json.empty() ? "out of memory" : "storage full or failing");
    t_.failed(millis());
  }
  return ok;
}

void SettingsStore::acceptLoss() {
  if (!unreadable_) return;
  unreadable_ = false;
  Preferences p;
  if (!p.begin(kNamespace, false)) return;
  const size_t n = p.getBytesLength(kKey);
  if (n) {
    std::string old(n, '\0');
    p.getBytes(kKey, &old[0], n);
    p.remove(kBadKey);
    if (p.putBytes(kBadKey, old.data(), n) != n) Serial.println("WARN no room to keep a copy of the unreadable settings");
  }
  p.end();
}

void SettingsStore::erase() {
  Preferences p;
  if (p.begin(kNamespace, false)) {
    p.clear();
    p.end();
  }
  unreadable_ = false;
  t_.saved();
}

void SettingsStore::loop(const NodeConfig &cfg, uint32_t now, uint32_t quietMs) {
  if (!unreadable_ && t_.due(now, quietMs)) saveNow(cfg);
}

}  // namespace aether
