// Node settings in the ESP32's NVS flash, as the JSON from aether/config.h. Saves are batched (a
// change marks the settings dirty; they're written a few seconds later) so constant editing
// doesn't wear out the flash.
#pragma once

#include "aether/config.h"

namespace aether {

class SettingsStore {
 public:
  // Loads stored settings into cfg. Returns false if there are none (first boot) or they're
  // unreadable; cfg is left at its defaults then, and `corrupt` says which.
  bool load(NodeConfig &cfg, bool &corrupt);
  bool saveNow(const NodeConfig &cfg);
  // Factory reset: removes the stored settings (next boot starts from defaults)
  void erase();

  void markDirty(uint32_t nowMs) {
    dirty_ = true;
    dirtyAt_ = nowMs;
  }
  // Writes pending changes once they've been quiet for `quietMs`. Call every loop.
  void loop(const NodeConfig &cfg, uint32_t nowMs, uint32_t quietMs = 3000);
  bool dirty() const { return dirty_; }
  void markClean() { dirty_ = false; }

 private:
  bool dirty_ = false;
  uint32_t dirtyAt_ = 0;
};

}  // namespace aether
