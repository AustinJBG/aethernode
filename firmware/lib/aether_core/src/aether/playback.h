// Standalone playback (SPEC "Node control"): live values, stored scenes (the page calls them
// looks) with fades, up to 8 cue lists and a power-up scene, run on the node itself. Pure C++.
// Cue lists run independently, each with its own position, delay and follow; when two set the
// same light, the latest wins.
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

struct CueList {
  uint8_t id = 1;  // 1-8
  std::string name;
  std::vector<Cue> cues;
};

// A timed event: at this time on these days, do this. Runs on the node's clock (NTP).
struct ScheduleEvent {
  enum class Do : uint8_t { Look, Go, Cue, Release };
  bool on = true;
  std::string name;
  uint16_t minute = 0;   // of the day, 0-1439 (local time)
  uint8_t days = 0x7F;   // bit 0 = Sunday ... bit 6 = Saturday
  Do act = Do::Look;
  uint16_t look = 0;     // Look
  uint8_t list = 1;      // Go, Cue
  uint16_t cue = 1;      // Cue (1-based)
  int32_t fadeMs = -1;   // Look: -1 = the look's own
};

// True if the event should run in this minute (weekday 0 = Sunday, minute of the day)
bool scheduleDue(const ScheduleEvent &e, int weekday, int minuteOfDay);

struct Show {
  std::vector<Scene> scenes;
  std::vector<CueList> lists = {CueList{1, "Main", {}}};  // always at least one
  std::vector<ScheduleEvent> schedule;
  uint16_t powerUpScene = 0;  // 0 = none
};

std::string showToJson(const Show &show);
// Replaces `show` with the JSON's contents; on error `show` is unchanged.
bool showFromJson(const std::string &json, Show &show, std::string &err);
const Scene *findScene(const Show &show, uint16_t id);
uint16_t nextSceneId(const Show &show);
const CueList *findList(const Show &show, uint8_t id);
size_t cueCount(const Show &show);  // across every list

class Playback {
 public:
  static constexpr size_t kMaxScenes = 64;
  static constexpr size_t kMaxCues = 100;  // across every list
  static constexpr size_t kMaxLists = 8;
  static constexpr size_t kMaxEvents = 32;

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

  // Cue lists (list = its id, 1-8)
  bool cueGo(uint8_t list = 1);    // next cue (the first, if none is running)
  bool cueBack(uint8_t list = 1);  // previous cue
  bool cueGoTo(size_t index, uint8_t list = 1);
  int currentCue(uint8_t list = 1) const;  // -1 = none yet
  bool cueWaiting(uint8_t list = 1) const;

  // Hand every light back to the network (playback stops controlling them)
  void release();

  // Runs a schedule event's action now (whether or not it's on). False if its target is gone.
  bool runEvent(const ScheduleEvent &e);
  // Runs every event due in this minute, once per minute: call it with the local time whenever
  // the clock is set. dayKey is any number that changes each day (e.g. the day of the year).
  // Returns how many ran.
  int runSchedule(int dayKey, int weekday, int minuteOfDay);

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
  struct ListState {
    int cue = -1;
    int pending = -1;          // cue waiting for its delay
    uint32_t pendingAt = 0;
    bool followArmed = false;  // current cue follows when its fade is done
    uint32_t fadeEnd = 0;
  };
  void fadeTo(uint8_t lightId, const FixtureValues &v, uint32_t ms, FadeCurve c);
  const std::vector<Cue> *cues(uint8_t list) const;
  ListState *state(uint8_t list);
  void startCue(uint8_t list, size_t index);
  void applyCue(uint8_t list, size_t index);
  FixtureValues currentOutput(uint8_t lightId) const;

  const Clock &clock_;
  Merger &merger_;
  const Patch &patch_;
  Show &show_;
  LightState st_[256];

  ListState lists_[kMaxLists];  // by list id - 1
  int32_t lastScheduleKey_ = -1;
};

}  // namespace aether
