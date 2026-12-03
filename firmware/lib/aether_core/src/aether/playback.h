// Standalone playback (SPEC "Node control"): live values, stored scenes (the page calls them
// looks) with fades, up to 8 cue lists and a power-up scene, run on the node itself. Pure C++.
// Cue lists run independently, each with its own position, delay and follow; when two set the
// same light, the latest wins.
//
// The programmer is what you set by hand (Live, /api/fixture, OSC). As on a lighting console it
// sits over the looks and cues until it's cleared, so a look recalled under it shows only on the
// lights the programmer doesn't hold. Editing a look puts it in the programmer, live, to change
// and then update.
//
// Playback is one merge source at priority 50, below the network on purpose: as soon as Onyx
// sends, it takes over, and when Onyx stops, control falls back to playback. "Release" hands
// every light back to the network. (The page calls playback "local control".)
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <functional>
#include <vector>

#include "by_light.h"
#include "hal.h"
#include "merge.h"
#include "output_driver.h"
#include "patch.h"

namespace aether {

enum class FadeCurve : uint8_t { Linear, SCurve };

// A cue list's place in time, as times left from now (a node's clock means nothing to another)
struct CueTiming {
  uint8_t list = 0;
  int16_t cue = -1;      // its cue, -1 = none
  int16_t pending = -1;  // a cue waiting for its delay, -1 = none
  bool follow = false;   // the cue goes on to the next by itself
  uint32_t fadeLeftMs = 0, followLeftMs = 0, pendingLeftMs = 0;
};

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
// A day number for runSchedule that goes up by one each day, over the new year too (A-76: the
// year * 366 + day of the year it used jumped at the new year, and a jump runs no missed minutes).
// year as in struct tm (since 1900), yday 0-365.
int scheduleDay(int year, int yday);

struct Show {
  std::vector<Scene> scenes;
  std::vector<CueList> lists = {CueList{1, "Main", {}}};  // always at least one
  std::vector<ScheduleEvent> schedule;
  uint16_t powerUpScene = 0;  // 0 = none
};

std::string showToJson(const Show &show);
// Replaces `show` with the JSON's contents; on error `show` is unchanged.
bool showFromJson(const std::string &json, Show &show, std::string &err);
// The same from text that isn't a string of its own (part of a bigger one): no copy is made
bool showFromJson(const char *json, size_t n, Show &show, std::string &err);
// Cuts `s` to at most `maxBytes` bytes without splitting a UTF-8 character. Names are held to 32
// bytes: a longer one is shortened when it's recorded or loaded (it used to be accepted when
// recorded and then make the whole saved show unreadable).
void clipUtf8(std::string &s, size_t maxBytes = 32);
const Scene *findScene(const Show &show, uint16_t id);

// A whole show from a page, which says which revision of the show it loaded (hasBase false: a
// sender that doesn't say, as before 0.19.19; taken as it is). Stale: the show has changed since
// (another page, Companion, the cluster) and none of it is taken, or that work would be undone.
// Applied: the show is replaced and the revision goes up.
// TooBig: it would make the show bigger than mayGrow allows (as Playback::mayGrow; unset, the
// show is held to capacity::kShowMax), and none of it is taken (0.31.0).
enum class ShowEdit : uint8_t { Applied, Stale, Bad, TooBig };
ShowEdit applyShowEdit(const char *json, size_t n, bool hasBase, uint32_t base, uint32_t &rev, Show &show, std::string &err,
                       const std::function<bool(size_t was, size_t now, std::string &why)> &mayGrow = nullptr);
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

  // The programmer: one light (or every patched light), faded over fadeMs (0 = at once)
  bool setLight(uint8_t lightId, const FixtureValues &v, uint32_t fadeMs = 0);
  void setAll(const FixtureValues &v, uint32_t fadeMs = 0);
  // Clears the programmer (or just these lights): each fades to the look or cue under it, or out
  // if there's none, and then goes back to the network. Also ends an edit when all is cleared.
  void clearProgrammer(uint32_t fadeMs = 0);
  void clearProgrammer(const std::vector<uint8_t> &ids, uint32_t fadeMs = 0);
  bool inProgrammer(uint8_t lightId) const { return prog_[lightId].active && !prog_[lightId].releasing; }
  size_t programmerCount() const;
  // Edit a look: the programmer is cleared and loaded with it (faded over fadeMs), so it's live.
  bool editScene(uint16_t id, uint32_t fadeMs = 0);
  uint16_t editing() const { return editing_; }
  // Stores the programmer in the look (the one being edited if id is 0): its lights take their
  // programmer values and lights it didn't have are added. The look then plays under the
  // cleared programmer, so nothing on stage changes. False if there's no such look.
  bool updateScene(uint16_t id = 0);
  // Ends an edit without storing it: the programmer is cleared
  void cancelEdit(uint32_t fadeMs = 0);

  // Recall a scene; fadeMs < 0 uses the scene's own fade
  bool goScene(uint16_t id, int32_t fadeMs = -1);

  // Record what's lit right now (from any source) as a new scene, or over an existing one (id).
  // Returns the scene's id, 0 if the show is full.
  // mustBeNew: `id` is for a new look, so if a look has it already nothing is recorded (0). A
  // page that picked the next free id from an old copy of the show replaced another page's look.
  uint16_t record(const std::string &name, uint32_t fadeMs, uint16_t id = 0, bool mustBeNew = false);
  // How many lights it holds a state for (memory: each is a separate small block)
  size_t lightStates() const { return st_.count() + prog_.count(); }

  // Cue lists (list = its id, 1-8)
  bool cueGo(uint8_t list = 1);    // next cue (the first, if none is running)
  bool cueBack(uint8_t list = 1);  // previous cue
  bool cueGoTo(size_t index, uint8_t list = 1);
  int currentCue(uint8_t list = 1) const;  // -1 = none yet
  bool cueWaiting(uint8_t list = 1) const;

  // Taking over a cluster from a leader that's gone: hold this light at the look it had, and
  // put a cue list back at the cue it was on (-1 = none), without running anything
  void hold(uint8_t lightId, const FixtureValues &v) { fadeTo(lightId, v, 0, FadeCurve::Linear); }
  void setCuePosition(uint8_t list, int cue);
  // Where a cue list is in time (0.23.0, A-61): what the leader sends, so whoever leads next
  // carries on with its fade, delay and follow (they used to stop where they were)
  CueTiming timing(uint8_t list) const;
  // Carries on from the held look: the cue fades the rest of the way, then follows on time
  void resume(const CueTiming &t);
  // The last look recalled (not by a cue), while its fade runs: 0 when none
  uint16_t fadingScene(uint32_t &leftMs) const;
  // That look again over what's held, the rest of its fade (no one-shot effects fired again)
  void resumeScene(uint16_t id, uint32_t leftMs);

  // Clear everything: the programmer, the looks and the cue lists. Every light goes back to the
  // network (playback stops controlling them).
  void release();

  // Release one scene (Onyx: Release on its playback). The lights it holds now (not taken since by
  // another scene or a cue) fade out over fadeMs (< 0: the scene's own fade) and are let go: back
  // to the network, or to the programmer over them. False if there's no such scene.
  bool releaseScene(uint16_t id, int32_t fadeMs = -1);
  // Release a cuelist: the lights its cues hold fade out the same way (< 0: the current cue's
  // fade), and the list goes back to before its first cue (GO runs cue 1). False if no such list.
  bool releaseList(uint8_t list, int32_t fadeMs = -1);
  // Who holds a light now: a scene's id, kListOwner | list for a cuelist, 0 for none (held by a
  // new leader's snapshot, or let go). Not kept over a restart or a leader change.
  static constexpr uint16_t kListOwner = 0x8000;
  uint16_t owner(uint8_t lightId) const { return owner_[lightId]; }

  // A scene's number, changed (1-999). Every reference follows: the cues and schedule events that
  // use it, the power-up scene, what's on stage. Taken: another scene has that number.
  enum class Renumber : uint8_t { Done, NoScene, Taken, Bad };
  Renumber renumberScene(uint16_t from, uint16_t to);

  // Runs a schedule event's action now (whether or not it's on). False if its target is gone.
  bool runEvent(const ScheduleEvent &e);
  // Runs every event due in this minute, once per minute: call it with the local time whenever
  // the clock is set. dayKey goes up by one each day (scheduleDay). Returns how many ran.
  // Minutes it wasn't called for, up to kCatchUpMin back, run then, each once (A-76: a busy loop,
  // a restart or the spring clock change skipping 18:00 lost the event). The clock going back up
  // to kRepeatMin (the autumn change) runs nothing until it passes the last minute run; further
  // back, or forward by more than kCatchUpMin, is a new clock: only that minute runs.
  static constexpr int32_t kCatchUpMin = 90, kRepeatMin = 120;
  int runSchedule(int dayKey, int weekday, int minuteOfDay);
  // The last minute run (dayKey * 1440 + minute, -1 = none): kept over a restart (A-77)
  int32_t lastScheduleKey() const { return lastScheduleKey_; }
  void setLastScheduleKey(int32_t k) { lastScheduleKey_ = k; }
  // A cluster member, which doesn't run the schedule (the leader does): it notes each minute as
  // seen, so that taking over the lead mid-minute doesn't run that minute's events again (T-10: a
  // Go run by the old leader at 18:30:00 ran a second time on the new one, advancing the list
  // twice). Minutes after the last one seen still catch up as usual.
  void scheduleSeen(int dayKey, int minuteOfDay) { lastScheduleKey_ = dayKey * 1440 + minuteOfDay; }

  // Advance fades and cue timing; feeds the merger. Call before the merger ticks.
  void tick();

  // A look's or cue's Go reached a light whose look has a one-shot effect (fxOneShot): fire it,
  // so going to the same look again fires it again (see NodeCore::fire)
  std::function<void(uint8_t lightId)> onFire;
  // A look recalled, a cue run or a light set here touched this light: wake it if it was put to
  // sleep (NodeCore::wake). A-126: a sleeping light stayed dark when the same look was recalled.
  std::function<void(uint8_t lightId)> onWake;
  // Clear all from the schedule: what goes with release() on the page, OSC and the console (the
  // effects and the parks: NodeCore). A-143: the schedule's Clear all left them running.
  std::function<void()> onReleaseAll;
  // Asked before recording a look, adding lights to one or renaming one makes the show bigger,
  // with its size before and after (capacity::showBytes): false refuses the change, saying why
  // (0.31.0). Unset: the show is held to capacity::kShowMax.
  std::function<bool(size_t was, size_t now, std::string &why)> mayGrow;
  // Why the last record, update or rename was refused ("" if it wasn't)
  const std::string &refusal() const { return refusal_; }

  bool controls(uint8_t lightId) const { return st_[lightId].active || prog_[lightId].active; }
  // What a light was last set to locally (the end of its fade): the programmer's value, else the
  // look's or cue's; false if none
  bool target(uint8_t lightId, FixtureValues &v) const {
    if (inProgrammer(lightId)) {
      v = prog_[lightId].to;
      return true;
    }
    if (!st_[lightId].active) return false;
    v = st_[lightId].to;
    return true;
  }
  bool fading() const;
  // Removes a scene and any cue that uses it
  bool deleteScene(uint16_t id);
  // A look's name and stored fade, and nothing else in the show: name "" keeps it (cut to 32
  // bytes), fadeMs < 0 keeps it. False if there's no such look. (The page used to save the whole
  // show for this, which saved its unsaved cue and schedule edits too.)
  bool setScene(uint16_t id, const std::string &name, int32_t fadeMs);

 private:
  struct LightState {  // two per light in use: 32 bytes, the fade's length and the flags share a word
    uint32_t start = 0;
    uint32_t dur : 24;       // the fade, ms (up to 4.6 h; fades stop at 600 s)
    uint32_t active : 1;
    uint32_t releasing : 1;  // programmer: fading back to what's under it
    uint32_t scurve : 1;     // the fade's curve is S (else linear)
    uint32_t ending : 1;     // releasing, and its last value has gone out this tick: let go next tick
    FixtureValues from, to, cur;
    LightState() : dur(0), active(0), releasing(0), scurve(0), ending(0) {}
    void setDur(uint32_t ms) { dur = ms > 0xFFFFFF ? 0xFFFFFF : ms; }
  };
  static_assert(sizeof(LightState) <= 32, "LightState: two per light");
  struct ListState {
    int cue = -1;
    int pending = -1;          // cue waiting for its delay
    uint32_t pendingAt = 0;
    bool followArmed = false;  // current cue follows when its fade is done
    uint32_t fadeEnd = 0;      // when it follows: the fade's end plus the cue's follow time
    uint32_t fadeAt = 0;       // when the current cue's fade ends
    uint16_t cueScene = 0;     // the current cue's look, to find it again after an edit (0 = not yet)
  };
  // The list's place after the show changed under it (A-142): the same cue where it went, or,
  // when that cue is gone, just before where it was (GO runs the next). It was reset or left on
  // an index that now meant another cue.
  void keepPlace(uint8_t list);
  void keepPlaces();
  uint16_t scene_ = 0;  // the last look recalled by goScene, and when its fade ends
  uint32_t sceneAt_ = 0;
  void fadeTo(uint8_t lightId, const FixtureValues &v, uint32_t ms, FadeCurve c, uint16_t owner = 0);
  // The lights `owner` holds fade to dark over ms and are let go (see releaseScene)
  void releaseOwned(uint16_t owner, uint32_t ms);
  uint16_t owner_[256] = {0};  // who holds each light (see owner()): 512 bytes
  void progTo(uint8_t lightId, const FixtureValues &v, uint32_t ms);
  void progRelease(uint8_t lightId, uint32_t ms);
  const std::vector<Cue> *cues(uint8_t list) const;
  ListState *state(uint8_t list);
  void startCue(uint8_t list, size_t index);
  void applyCue(uint8_t list, size_t index);
  FixtureValues currentOutput(uint8_t lightId) const;

  const Clock &clock_;
  Merger &merger_;
  const Patch &patch_;
  Show &show_;
  // By light ID, for the lights that have been given a value (these were 256 entries each: 16 KB)
  ByLight<LightState> st_;    // looks and cues
  ByLight<LightState> prog_;  // the programmer, over them
  uint16_t editing_ = 0;

  ListState lists_[kMaxLists];  // by list id - 1
  int32_t lastScheduleKey_ = -1;
  std::string refusal_;
  bool grows(size_t was, size_t now);  // asks mayGrow; false (refusal_ set) to refuse
};

}  // namespace aether
