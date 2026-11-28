#include "settings_store.h"

#include <Preferences.h>

#include <string>

namespace aether {

static const char *kNamespace = "aether";
static const char *kKey = "cfg";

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
    return false;
  }
  cfg = c;
  return true;
}

bool SettingsStore::saveNow(const NodeConfig &cfg) {
  const std::string json = configToJson(cfg, true);
  Preferences p;
  if (!p.begin(kNamespace, false)) return false;
  const bool ok = p.putBytes(kKey, json.data(), json.size()) == json.size();
  p.end();
  if (ok) dirty_ = false;
  return ok;
}

void SettingsStore::erase() {
  Preferences p;
  if (p.begin(kNamespace, false)) {
    p.clear();
    p.end();
  }
  dirty_ = false;
}

void SettingsStore::loop(const NodeConfig &cfg, uint32_t now, uint32_t quietMs) {
  if (dirty_ && now - dirtyAt_ >= quietMs) saveNow(cfg);
}

}  // namespace aether
