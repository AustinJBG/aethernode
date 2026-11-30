// The node's show (scenes, cues, power-up scene) as /show.json on the board's LittleFS partition,
// which has more room than NVS. Saves are batched like the settings.
#pragma once

#include "aether/playback.h"
#include "aether/save_timer.h"

namespace aether {

class ShowStore {
 public:
  bool begin();  // mounts the filesystem (formats it on first use)
  bool load(Show &show);
  // The stored show couldn't be read at this boot. It's kept as /show.bad and the node starts
  // with an empty one (which a cluster node must not publish: see main.cpp).
  bool unreadable() const { return unreadable_; }
  const std::string &loadError() const { return loadError_; }
  bool saveNow(const Show &show);
  uint32_t saveFailures() const { return t_.failures(); }
  void erase();  // factory reset: removes the stored show
  void markDirty(uint32_t nowMs) { t_.markDirty(nowMs); }
  void loop(const Show &show, uint32_t nowMs, uint32_t quietMs = 3000) {
    if (t_.due(nowMs, quietMs)) saveNow(show);
  }
  bool dirty() const { return t_.dirty(); }

 private:
  bool readFile(const char *path, Show &show, std::string &err);
  bool mounted_ = false;
  bool unreadable_ = false;
  std::string loadError_;
  SaveTimer t_;
};

}  // namespace aether
