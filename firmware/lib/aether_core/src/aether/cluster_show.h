// The cluster's show on each node (0.23.0, T-06): the node's role, who sends to each light, when a
// member passes console input on, carrying on as the next leader, and which half of a received
// version changed. Pure C++ over Core, Playback and NodeCore. This used to live in
// src/cluster_link.cpp, where no test ran it; the radio, the storage and the crypto stay there.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

#include "by_light.h"
#include "cluster.h"
#include "node_core.h"
#include "playback.h"

namespace aether {
namespace cluster {

enum class Role { Alone, Settling, Leader, Member };
// Settling: listening after a start or a channel change (see Settle), or giving way to a member on
// an older frame format (Core::yielding). It neither leads nor sends to lights then.
Role roleOf(const Core &core, Settle &settle, uint32_t now);

// Who sends to a light (A-66): the node chosen for it (sentBy), while that node is heard and has
// settled, else the leader. "Heard" is a Hello within kOwnerQuietMs: when the chosen node went,
// nobody sent to its lights until it dropped out of the member list (6 s), and when it came back
// it took them again while it was still listening, so they went quiet for 3 s more.
constexpr uint32_t kOwnerQuietMs = 3000;
uint64_t ownerOf(uint64_t sentBy, uint64_t self, bool selfSettled, const Core &core, uint32_t now);

// A console source a member passes on to the leader (O-05): when its slots, priority or name change
// (at most every kForwardEveryMs), and once a second while nothing changes, so the leader's merge
// keeps it (it lets a source go after 2.5 s). Every packet went, about 33 times a second from
// every member that heard the console.
constexpr uint32_t kForwardEveryMs = 30, kForwardKeepMs = 1000;
struct Forward {
  uint8_t tag = 0, kind = 0, priority = 100;
  char name[kInputName + 1] = {0};  // (fixed: no heap per packet, A-42)
  uint8_t slots[512];
  uint16_t n = 0;
  bool dirty = false;
  uint32_t sentMs = 0, heardMs = 0;
  Forward() { memset(slots, 0, sizeof(slots)); }
  // A packet came: true if it changed anything (it then goes at the next due())
  // The name is cut to kInputName
  bool take(uint8_t kind, uint8_t priority, const char *name, const uint8_t *s, size_t n, uint32_t now);
  bool due(uint32_t now) const { return now - sentMs >= (dirty ? kForwardEveryMs : kForwardKeepMs); }
  void sent(uint32_t now) { dirty = false, sentMs = now; }
};

// What a member keeps of the leader's show, to carry on with if it leads next (A-61)
constexpr uint32_t kSnapshotKeepMs = 20000;  // how old it can be
struct Carry {
  ByLight<FixtureValues> snap;  // each light's look, before the masters
  bool hasSnap[256] = {false};
  uint32_t snapAt = 0;  // the leader's last look frame (it sends changes as they happen)
  ShowState state;
  uint32_t stateAt = 0;
  Timing timing;
  uint32_t timingAt = 0;
};
// Became the leader: every light held at the look it had; the fades, delays and follows carry on
// with the time they had left when the last leader went quiet; its submasters, effects and parks
// are put back. (Fades used to stop where they were, a follow never came, effects stopped and
// every submaster went to full.) Returns how many lights it holds: 0, and nothing done, when the
// copy is too old. The grand master and blackout are the caller's (they're stored).
size_t takeOver(const Carry &c, uint32_t now, Playback &pb, NodeCore &node);
// What the leader sends of its timing
Timing timingOf(const Playback &pb);
// And of its show: the cue lists' places, masters, blackout, programmer, submasters, effects and
// parked lights
ShowState stateOf(const Playback &pb, NodeCore &node, const NodeConfig &cfg);

// A version's text: the settings' length, a newline, the settings, then the show. Where each half
// is, and whether it differs from ours (by hash) (O-06: every version was applied and written to
// flash whole, on every node, for any edit anywhere)
struct Halves {
  bool ok = false;
  size_t cfgAt = 0, cfgLen = 0, showAt = 0, showLen = 0;
  bool settings = false, show = false;  // changed
};
Halves compareBlob(const std::string &blob, uint32_t cfgHash, uint32_t showHash);

}  // namespace cluster
}  // namespace aether
