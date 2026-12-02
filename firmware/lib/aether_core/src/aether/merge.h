// Input merge, per fixture, the way a console merges sACN (SPEC "Inputs and arbitration").
// Pure C++.
//
// - Every input is a source with a priority. Highest priority wins per fixture; at equal priority
//   the source that changed that fixture most recently wins (LTP), with an option for HTP on the
//   dimmer.
// - sACN per-address priority (start code 0xDD) is honoured: the priority at a fixture's first
//   channel applies to the whole fixture, and 0 means "not controlling this fixture".
// - A network source drops out after `timeoutMs` (2.5 s) of silence, or at once on stream
//   terminated. Control passes to the next source through a crossfade, never a snap.
// - With no source left the fixture holds its last look.
// - Park overrides everything but identify. Effects, then submasters, grand master and blackout
//   apply after the merge.
// - A local source (playback, park, identify) that takes over because of its own change snaps:
//   it brings its own fade. Falling back to a source after one drops out crossfades.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "hal.h"
#include "output_driver.h"
#include "effects.h"
#include "patch.h"

namespace aether {

enum class SourceKind : uint8_t { Sacn, ArtNet, Usb, Playback, Park, Identify };

// Default priorities (configurable)
struct MergeConfig {
  int usbPriority = 150;
  int artnetPriority = 100;
  int playbackPriority = 50;
  uint32_t timeoutMs = 2500;
  uint32_t crossfadeMs = 1000;  // 0 = snap
  bool htpDimmer = false;
};

constexpr int kParkPriority = 1000;      // above any sACN priority (max 200)
constexpr int kIdentifyPriority = 1100;  // above park, so Flash works on a parked light

struct SourceId {
  uint8_t bytes[16] = {0};  // sACN CID, or IP for Art-Net, or a fixed tag
  bool operator==(const SourceId &o) const { return memcmp(bytes, o.bytes, 16) == 0; }
  static SourceId fromIp(const uint8_t ip[4]);
  static SourceId fixed(uint8_t tag);
};

class Merger {
 public:
  // Network sources (sACN, Art-Net, USB) share kNetSources slots; playback, park and Flash have
  // slots of their own beyond them (A-73: eight senders on the universe, spoofed or test tools on
  // a venue network, filled the table and the page's faders, cues, park and Flash did nothing)
  static constexpr size_t kNetSources = 8;
  static constexpr size_t kMaxSources = kNetSources + 3;

  Merger(const Clock &clock, const Patch &patch, MergeConfig cfg = MergeConfig()) : clock_(clock), patch_(patch), cfg_(cfg) {}

  // Call after the patch changes
  void resize();
  // After a patch change that can add, remove or reorder fixtures: from[i] is the old index of the
  // fixture now at i, or -1 for a new one. Every source's values and each fixture's state (what it
  // holds, who controls it) move with their fixture; a removed fixture's are dropped. (Kept by
  // position, a park, a Flash or a held look landed on the neighbour of a removed light.)
  void remap(const std::vector<int> &from);

  // Universe data from a network or USB source. priority is the sACN packet priority (ignored for
  // Art-Net and USB, which use their configured priority).
  void onUniverse(const SourceId &id, SourceKind kind, const char *name, uint16_t universe, uint8_t priority,
                  const uint8_t *slots, size_t slotCount);
  // sACN per-address priority (0xDD) for a universe. Holds until the source stops sending it.
  void onPerAddressPriority(const SourceId &id, uint16_t universe, const uint8_t *prio, size_t count);
  // sACN stream terminated: drop the source at once
  void onTerminated(const SourceId &id);

  // Direct values from node playback, the API or park (fixture index in the patch)
  void setDirect(SourceKind kind, size_t fixture, const FixtureValues &v);
  void releaseDirect(SourceKind kind, size_t fixture);
  void releaseAll(SourceKind kind);

  void setGrandMaster(uint8_t gm) { gm_ = gm; }
  uint8_t grandMaster() const { return gm_; }
  bool blackout() const { return blackout_; }
  // Submaster level per fixture (the group masters it's in, combined), after the merge like the
  // grand master. 255 = no change.
  void setSubmaster(size_t fixture, uint8_t level) {
    if (fixture < out_.size()) out_[fixture].sub = level;
  }
  uint8_t submaster(size_t fixture) const { return fixture < out_.size() ? out_[fixture].sub : 255; }
  // Effects applied to each merged look (not over park or identify), before the masters
  void setEffects(const Effects *fx) { fx_ = fx; }
  void setBlackout(bool on) { blackout_ = on; }
  MergeConfig &config() { return cfg_; }

  // Recomputes every fixture. Returns true if any output changed.
  bool tick();

  size_t fixtureCount() const { return out_.size(); }
  // What goes to the light: after grand master and blackout
  const FixtureValues &output(size_t fixture) const { return out_[fixture].finalV; }
  // The merge result before grand master and blackout (what a scene records)
  const FixtureValues &merged(size_t fixture) const { return out_[fixture].merged; }
  // A look for this fixture with what goes over it: its effects (not over park or identify),
  // submaster, grand master and blackout. output() is finish(merged()).
  FixtureValues finish(size_t fixture, FixtureValues look, uint32_t now) const;
  // Name of the source controlling a fixture ("" = holding last look)
  const char *controller(size_t fixture) const;
  // A source controls it (A-127: the name was the test, and a sender with no name never did)
  bool controlled(size_t fixture) const { return fixture < out_.size() && out_[fixture].controller >= 0; }
  // Packets from new network sources turned away because kNetSources were already sending (status)
  uint32_t refusedPackets() const { return refused_; }
  SourceKind controllerKind(size_t fixture) const;
  bool parked(size_t fixture) const;
  size_t activeSources() const;

  // The sources sending right now, for the status page
  struct SourceView {
    const char *name;
    SourceKind kind;
    int priority;
    size_t fixtures;  // fixtures this source has a live value for
  };
  size_t sourceViews(SourceView *out, size_t cap) const;

 private:
  struct Entry {
    FixtureValues v;
    int prio = 0;
    uint32_t changedMs = 0;
    uint32_t seenMs = 0;
    bool valid = false;
  };
  struct Source {
    bool used = false;
    uint32_t gen = 0;  // changes when the slot is reused by another source
    SourceId id;
    SourceKind kind = SourceKind::Sacn;
    char name[33] = {0};
    int basePriority = 100;
    uint32_t lastSeenMs = 0;
    bool timesOut = true;
    std::vector<Entry> entries;  // per fixture
    std::vector<uint16_t> papUniverses;  // universes with per-address priority
    std::vector<std::vector<uint8_t>> pap;
    std::vector<uint32_t> papSeenMs;
  };
  struct Out {
    int controller = -1;  // source index
    SourceKind controllerKind = SourceKind::Sacn;
    uint32_t controllerGen = 0;
    FixtureValues merged;  // before grand master
    FixtureValues finalV;
    uint8_t sub = 255;
    FixtureValues fadeFrom;
    uint32_t fadeStartMs = 0;
    bool fading = false;
  };

  static constexpr uint32_t kOldMs = 0x40000000u;
  int findOrAddSource(const SourceId &id, SourceKind kind, const char *name);
  const std::vector<uint8_t> *papFor(const Source &s, uint16_t universe, uint32_t now) const;
  bool entryLive(const Source &s, const Entry &e, uint32_t now) const;
  void dropSource(int i);

  const Clock &clock_;
  const Patch &patch_;
  MergeConfig cfg_;
  Source sources_[kMaxSources];
  std::vector<Out> out_;
  uint32_t nextGen_ = 0;
  uint8_t gm_ = 255;
  const Effects *fx_ = nullptr;
  bool blackout_ = false;
  uint32_t refused_ = 0;
};

}  // namespace aether
