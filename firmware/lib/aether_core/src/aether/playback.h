// Standalone playback (SPEC "Node control"): live values, stored scenes with fades, a cue list
// and a power-up scene, run on the node itself. Pure C++.
//
// Playback is one merge source at priority 50, below the network on purpose: as soon as Onyx
// sends, it takes over, and when Onyx stops, control falls back to playback. "Release" hands
// every light back to the network. (The page calls playback "local control".)
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "hal.h"
#include "merge.h"
#include "output_driver.h"
#include "patch.h"

namespace aether {

enum class FadeCurve : uint8_t { Linear, SCurve };

struct SceneLight {
  uint8_t lightId = 0;
  FixtureValues v;
};

struct Scene {
  uint16_t id = 0;       // 1-999
  std::string name;
  uint32_t fadeMs = 2000;
  FadeCurve curve = FadeCurve::SCurve;
  std::vector<SceneLight> lights;  // lights not listed keep their look
};

struct Cue {
  uint16_t sceneId = 0;
  std::string name;
  int32_t fadeMs = -1;       // -1 = the scene's own fade
  uint32_t delayMs = 0;      // wait after GO before the fade starts
  bool follow = false;       // go to the next cue by itself when this one finishes
  uint32_t followMs = 0;     // ...after this extra wait
};

struct Show {
  std::vector<Scene> scenes;
  std::vector<Cue> cues;
  uint16_t powerUpScene = 0;  // 0 = none
};

std::string showToJson(const Show &show);
// Replaces `show` with the JSON's contents; on error `show` is unchanged.
bool showFromJson(const std::string &json, Show &show, std::string &err);
const Scene *findScene(const Show &show, uint16_t id);
uint16_t nextSceneId(const Show &show);

class Playback {
 public:
  static constexpr size_t kMaxScenes = 64;
  static constexpr size_t kMaxCues = 100;

  Playback(const Clock &clock, Merger &merger, const Patch &patch, Show &show)
      : clock_(clock), merger_(merger), patch_(patch), show_(show) {}

  // Live control: one light (or every patched light), faded over fadeMs (0 = at once)
  bool setLight(uint8_t lightId, const FixtureValues &v, uint32_t fadeMs = 0);
  void setAll(const FixtureValues &v, uint32_t fadeMs = 0);

  // Recall a scene; fadeMs < 0 uses the scene's own fade
  bool goScene(uint16_t id, int32_t fadeMs = -1);

  // Record what's lit right now (from any source) as a new scene, or over an existing one (id).
  // Returns the scene's id, 0 if the show is full.
  uint16_t record(const std::string &name, uint32_t fadeMs, uint16_t id = 0);

  // Cue list
  bool cueGo();    // next cue (the first, if none is running)
  bool cueBack();  // previous cue
  bool cueGoTo(size_t index);
  int currentCue() const { return cue_; }  // -1 = none yet
  bool cueWaiting() const { return pendingCue_ >= 0; }

  // Hand every light back to the network (playback stops controlling them)
  void release();

  // Advance fades and cue timing; feeds the merger. Call before the merger ticks.
  void tick();

  bool controls(uint8_t lightId) const { return st_[lightId].active; }
  // The look a light was last set to locally (the end of its fade); false if none
  bool target(uint8_t lightId, FixtureValues &v) const {
    if (!st_[lightId].active) return false;
    v = st_[lightId].to;
    return true;
  }
  bool fading() const;
  // Removes a scene and any cue that uses it
  bool deleteScene(uint16_t id);

 private:
  struct LightState {
    bool active = false;
    FixtureValues from, to, cur;
    uint32_t start = 0, dur = 0;
    FadeCurve curve = FadeCurve::Linear;
  };
  void fadeTo(uint8_t lightId, const FixtureValues &v, uint32_t ms, FadeCurve c);
  void startCue(size_t index);
  void applyCue(size_t index);
  FixtureValues currentOutput(uint8_t lightId) const;

  const Clock &clock_;
  Merger &merger_;
  const Patch &patch_;
  Show &show_;
  LightState st_[256];

  int cue_ = -1;
  int pendingCue_ = -1;       // cue waiting for its delay
  uint32_t pendingAt_ = 0;
  bool followArmed_ = false;  // current cue follows when its fade is done
  uint32_t cueFadeEnd_ = 0;
};

}  // namespace aether
