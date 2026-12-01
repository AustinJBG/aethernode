// What a stand-alone node keeps over a restart that isn't a power cut (A-77, A-71). A crash, a
// watchdog or a software restart used to start the show over: blackout off, the grand master and
// submasters back to full, parks, effects and the cue lists' places gone, a light put to sleep
// woken, and the power-up scene in place of the look. The firmware keeps these bytes in memory a
// restart leaves alone (src/main.cpp); a power cut or new firmware leaves them unreadable, and the
// node starts as before. A cluster has its own: the next leader carries on (cluster_show.h).
// Pure C++.
#pragma once

#include <cstddef>
#include <cstdint>

#include "cluster_show.h"
#include "config.h"
#include "node_core.h"
#include "playback.h"

namespace aether {
namespace keep {

// Room for every light's look, the timing and the rest
constexpr size_t kMaxBytes = 3328;

struct Snapshot {
  cluster::Carry carry;  // each controlled light's look, the show's state and timing
  uint32_t asleep[8] = {0};  // the lights held asleep, by light ID
  int32_t scheduleKey = -1;  // the schedule's last minute (Playback::lastScheduleKey)
};

// What the node is showing now, into `out` (cap bytes): a mark, `firmware` (any number that
// changes with it), the length and a check over all of it. Returns the length, 0 if it doesn't fit.
// (Straight from the show, often: nothing is kept in between.)
size_t save(const Playback &pb, NodeCore &node, const NodeConfig &cfg, uint32_t firmware, uint8_t *out, size_t cap);
// False if the bytes aren't one (a power cut leaves noise), are damaged, or are from other firmware
bool decode(const uint8_t *b, size_t cap, uint32_t firmware, Snapshot &s);
// Marks the bytes as none (a factory reset, a restored backup: what they held no longer applies)
void forget(uint8_t *b, size_t cap);
// Puts it back as the node starts, before its first output: the looks held, the fades and follows
// carrying on from where they were, the masters, effects, parks and sleeps. The grand master and
// blackout are the caller's (s.carry.state.master, .blackout). Returns how many lights it holds.
size_t restore(const Snapshot &s, uint32_t now, Playback &pb, NodeCore &node);

}  // namespace keep
}  // namespace aether
