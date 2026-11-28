// Setup page and JSON API, served by the node itself (no internet needed).
//
//   GET  /                 setup page
//   GET  /api/status       live status (no login)
//   GET  /api/config       settings, secrets left out (no login)
//   POST /api/config       change settings (JSON, fields as in aether/config.h)
//   POST /api/pairing      {"on": true|false}
//   POST /api/identify     {"id": 3}
//   POST /api/reboot
//   GET  /api/wifi/scan    nearby Wi-Fi networks
// With an admin password set, every POST needs it (HTTP basic auth, user "admin").
#pragma once

#include <functional>

#include "aether/brmesh_driver.h"
#include "aether/config.h"
#include "aether/node_core.h"
#include "aether/pairing.h"
#include "net.h"
#include "settings_store.h"

namespace aether {

struct WebContext {
  NodeConfig *cfg;
  SettingsStore *store;
  NodeCore *node;
  BrMeshDriver *drv;
  Pairing *pairing;
  Net *net;
  const uint32_t *configVersion;  // bumped on every settings change, so open pages reload them
  std::function<void(bool)> setPairingMode;
  std::function<bool()> pairingMode;
  std::function<uint32_t()> pairingSecondsLeft;
  std::function<void()> configChanged;  // settings edited: rebuild the patch, mark for saving
};

class Web {
 public:
  void begin(const WebContext &ctx);
  void loop();
};

}  // namespace aether
