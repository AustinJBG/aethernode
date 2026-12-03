// How big the settings and the show may grow, and what each light, look and cue adds (0.32.0).
// Pure C++.
//
// Everything a node keeps is its settings (/config.json) and its show (/show.json), and each is
// held in three places with a limit of its own:
//
//   flash    the 128 KB filesystem holds both files, plus a temporary copy of the one being saved
//            (written beside it, then renamed over it): each file is held to 32 KB, 96 KB at a
//            save's peak, and the filesystem keeps the rest for itself
//   memory   a file is read back whole, and saving writes it out whole: the text, the document
//            parsed from it and the settings or show built from that, about four times the text at
//            the peak (cluster::roomToApply). A change that makes either one bigger is taken only
//            if this node could still read and save it with the memory free now.
//   cluster  a cluster shares the settings and the show as one version of at most cluster::kMaxBlob
//            (64 KB): 32 KB + 32 KB fits. In a cluster the memory rule is for both together, as
//            every member has to take the whole version in.
//
// A node that is over a limit already (a show made by older firmware, a backup) still loads and
// runs; it can't grow, and anything that makes it smaller is taken.
//
// The sizes here are upper bounds of the JSON text (configToJson with secrets, showToJson), worked
// out from the settings and show with no memory needed. test_capacity checks they're never under
// the real text, for the largest settings and show there can be.
//
// What grows, at most (JSON bytes; a name counts at its length with escapes and quotes, 34 for a
// plain 32-character name):
//   a light in the settings        96 + name, + 8 + its bulb code, + 28 in a cluster (who sends to
//                                  it), + 12 with a speed of its own, + 123 for an Aputure light,
//                                  + 16 placed on the map: 351 at most with a 32-character name
//   a light in a group             4
//   a group                        32 + name
//   a look                         72 + name
//   a light in a look              26 (dim and colour), 34 (+ white), 42 (+ an effect)
//   a cue list                     40 + name
//   a cue                          112 + name
//   a schedule event               128 + name
// In memory at run time, a light also has its state in the merge, the driver and playback (about
// 0.5-1 KB, more while several sources send to it), a look 32 bytes + its name + 9 bytes a light.
#pragma once

#include <cstddef>
#include <string>

#include "config.h"
#include "playback.h"

namespace aether {
namespace capacity {

constexpr size_t kSettingsMax = 32 * 1024;
constexpr size_t kShowMax = 32 * 1024;
constexpr size_t kMemoryFactor = 4;      // reading a file back takes about this much memory per byte of it
constexpr size_t kMemorySpare = 6144;    // and this much more, as cluster::roomToApply
constexpr size_t kLightRam = 1024;       // what a new light needs at run time, to leave room for

constexpr size_t kFixtureFixed = 96, kFixtureBulb = 8, kFixtureSentBy = 28, kFixtureSpeed = 12, kFixtureAputure = 123,
                 kFixturePos = 16;
// The most one light can add: every field, a 32-character name and a 32-character bulb code
constexpr size_t kLightMax = kFixtureFixed + 34 + kFixtureBulb + 34 + kFixtureSentBy + kFixtureSpeed + kFixtureAputure + kFixturePos;
constexpr size_t kGroupFixed = 32, kGroupLight = 4;
constexpr size_t kSceneFixed = 72, kListFixed = 40, kCueFixed = 112, kEventFixed = 128;
constexpr size_t kShowFixed = 64;
constexpr size_t kSettingsFixed = 1024;  // the settings with no strings, lights or groups

// A string's size in JSON: its escapes and its two quotes
size_t jsonString(const std::string &s);

size_t fixtureBytes(const FixtureConfig &f);
size_t groupBytes(const GroupConfig &g);
size_t settingsBytes(const NodeConfig &c);

size_t sceneLightBytes(const SceneLight &l);
size_t sceneBytes(const Scene &s);
size_t cueBytes(const Cue &c);
size_t listBytes(const CueList &l);  // with its cues
size_t eventBytes(const ScheduleEvent &e);
size_t showBytes(const Show &s);

// The memory free now, to judge a change by. Both 0: not checked (tests, and the limits alone).
struct Memory {
  size_t freeHeap = 0, largestBlock = 0;
  bool known() const { return freeHeap || largestBlock; }
};

// Whether this node could read and save data of `bytes` with `mem` free (and `extra` bytes more
// for what the change itself holds, such as a new light's state)
bool memoryFor(size_t bytes, const Memory &mem, size_t extra = 0);

// Whether stored data (`what`: "settings" or "show") may go from `was` to `now` bytes: never if it
// grows past `max`, or past what this node's memory could read again. Growth only: smaller or the
// same is always taken. `alsoHeld` is what has to be read along with it (in a cluster, the other
// half of the version). False with a message for the page in `why`.
bool mayGrow(const char *what, size_t was, size_t now, size_t max, const Memory &mem, std::string &why,
             size_t alsoHeld = 0, size_t extra = 0);

// One more light in these settings: its worst-case size (a 32-character name, a bulb code, an
// Aputure light's fields), checked as mayGrow does
bool roomForLight(const NodeConfig &c, const Memory &mem, std::string &why, size_t alsoHeld = 0);

}  // namespace capacity
}  // namespace aether
