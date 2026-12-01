// Node settings as the JSON from aether/config.h: in /config.json on the flash filesystem since
// 0.21.0, and in NVS too while they fit there (see settings_store.cpp). Saves are batched (a
// change marks the settings dirty; they're written a few seconds later) so constant editing
// doesn't wear out the flash.
#pragma once

#include "aether/config.h"
#include "aether/save_timer.h"

namespace aether {

class SettingsStore {
 public:
  // Loads stored settings into cfg. Returns false if there are none (first boot) or they're
  // unreadable; cfg is left at its defaults then, and `corrupt` says which.
  bool load(NodeConfig &cfg, bool &corrupt);
  // False if it couldn't be written, or mustn't be: after a load that found the stored settings
  // unreadable nothing is saved over them until acceptLoss(). (They used to be replaced with
  // defaults on that same boot: the Wi-Fi, the keys and every light gone, when going back to the
  // firmware that wrote them would have read them.)
  bool saveNow(const NodeConfig &cfg);
  bool unreadable() const { return unreadable_; }
  // Someone chose new settings (saved the setup page, restored a backup, adopted the node, reset
  // the network): they replace the unreadable ones, which are kept under a second key.
  void acceptLoss();
  // Failed saves in a row (0 = fine)
  uint32_t saveFailures() const { return t_.failures(); }
  // Factory reset: removes the stored settings (next boot starts from defaults)
  void erase();

  void markDirty(uint32_t nowMs) { t_.markDirty(nowMs); }
  uint32_t changes() const { return t_.changes(); }  // (O-03)
  // Writes pending changes once they've been quiet for `quietMs`. Call every loop.
  void loop(const NodeConfig &cfg, uint32_t nowMs, uint32_t quietMs = 3000);
  bool dirty() const { return t_.dirty(); }
  void markClean() { t_.markClean(); }

 private:
  SaveTimer t_;
  bool unreadable_ = false;
  bool fs_ = false;  // the filesystem is mounted
  bool mount();
};

}  // namespace aether
