// The node's show (scenes, cues, power-up scene) as /show.json on the board's LittleFS partition,
// which has more room than NVS. Saves are batched like the settings.
#pragma once

#include "aether/playback.h"

namespace aether {

class ShowStore {
 public:
  bool begin();  // mounts the filesystem (formats it on first use)
  bool load(Show &show);
  bool saveNow(const Show &show);
  void erase();  // factory reset: removes the stored show
  void markDirty(uint32_t nowMs) {
    dirty_ = true;
    dirtyAt_ = nowMs;
  }
  void loop(const Show &show, uint32_t nowMs, uint32_t quietMs = 3000) {
    if (dirty_ && nowMs - dirtyAt_ >= quietMs) saveNow(show);
  }
  bool dirty() const { return dirty_; }

 private:
  bool mounted_ = false;
  bool dirty_ = false;
  uint32_t dirtyAt_ = 0;
};

}  // namespace aether
