#include "cluster_show.h"

#include <algorithm>
#include <cstdlib>

namespace aether {
namespace cluster {

Role roleOf(const Core &core, Settle &settle, uint32_t now) {
  if (!core.active()) return Role::Alone;
  // (settled() first: it has to see each pass to know when the first member was heard)
  if (!settle.settled(now, !core.members().empty()) || core.yielding()) return Role::Settling;
  return core.isLeader() ? Role::Leader : Role::Member;
}

uint64_t ownerOf(uint64_t sentBy, uint64_t self, bool selfSettled, const Core &core, uint32_t now) {
  if (!sentBy) return core.leader();
  if (sentBy == self) return selfSettled ? self : core.leader();
  const Member *m = core.member(sentBy);
  return m && !m->settling && now - m->lastSeenMs <= kOwnerQuietMs ? sentBy : core.leader();
}

bool Forward::take(uint8_t k, uint8_t prio, const char *nm, const uint8_t *s, size_t count, uint32_t now) {
  heardMs = now;
  if (!nm) nm = "";
  const uint16_t c = static_cast<uint16_t>(std::min<size_t>(count, sizeof(slots)));
  const bool changed = k != kind || prio != priority || strncmp(nm, name, kInputName) != 0 || c != n || memcmp(slots, s, c) != 0;
  if (!changed) return false;
  kind = k, priority = prio, n = c;
  strncpy(name, nm, kInputName);
  name[kInputName] = '\0';
  memcpy(slots, s, c);
  dirty = true;
  return true;
}

Timing timingOf(const Playback &pb) {
  Timing t;
  for (uint8_t l = 1; l <= kMaxLists; l++) {
    const CueTiming c = pb.timing(l);
    if (c.cue >= 0 || c.pending >= 0) t.lists.push_back(c);
  }
  t.scene = pb.fadingScene(t.sceneLeftMs);
  if (!t.scene) t.sceneLeftMs = 0;
  return t;
}

ShowState stateOf(const Playback &pb, NodeCore &node, const NodeConfig &cfg) {
  ShowState s;
  const Merger &m = node.merger();
  for (uint8_t l = 0; l < kMaxLists; l++) s.cues[l] = static_cast<int16_t>(pb.currentCue(l + 1));
  s.master = m.grandMaster();
  s.blackout = m.blackout();
  s.programmer = static_cast<uint8_t>(std::min<size_t>(255, pb.programmerCount()));
  s.editing = pb.editing();
  s.more = true;
  for (const GroupConfig &g : cfg.groups) s.masters.push_back({g.id, node.groupMaster(g.id)});
  for (const Effects::Running &r : node.effects().running()) {
    ShowState::Fx f;
    f.id = r.id;
    f.type = static_cast<uint8_t>(r.spec.type);
    f.periodMs = static_cast<uint16_t>(std::min<uint32_t>(65535, r.spec.periodMs));
    f.size = r.spec.size;
    f.spread = r.spec.spread;
    f.lights = r.spec.lights;
    s.effects.push_back(std::move(f));
  }
  for (const FixtureConfig &f : cfg.fixtures) {
    const int i = node.patch().indexOfLight(f.lightId);
    if (i >= 0 && static_cast<size_t>(i) < m.fixtureCount() && m.parked(static_cast<size_t>(i))) s.parked.push_back(f.lightId);
  }
  return s;
}

size_t takeOver(const Carry &c, uint32_t now, Playback &pb, NodeCore &node) {
  if (!c.snapAt || now - c.snapAt > kSnapshotKeepMs) return 0;
  pb.release();
  size_t n = 0;
  for (int id = 1; id < 256; id++)
    if (c.hasSnap[id]) pb.hold(static_cast<uint8_t>(id), c.snap[id]), n++;
  // The times left as the last leader went quiet: they were measured at timingAt, and the look
  // held is from snapAt. The lights held still since then, so the fade goes on from there.
  const bool timed = c.timingAt && now - c.timingAt <= kSnapshotKeepMs;
  const uint32_t gone = timed && static_cast<int32_t>(c.snapAt - c.timingAt) > 0 ? c.snapAt - c.timingAt : 0;
  auto left = [&](uint32_t ms) { return ms > gone ? ms - gone : 0; };
  if (timed && c.timing.scene)
    if (const uint32_t l = left(c.timing.sceneLeftMs)) pb.resumeScene(c.timing.scene, l);
  bool done[kMaxLists] = {false};
  if (timed)
    for (CueTiming t : c.timing.lists) {
      if (t.list < 1 || t.list > kMaxLists) continue;
      t.fadeLeftMs = left(t.fadeLeftMs);
      t.followLeftMs = left(t.followLeftMs);
      t.pendingLeftMs = left(t.pendingLeftMs);
      pb.resume(t);
      done[t.list - 1] = true;
    }
  if (!c.stateAt) return n;
  for (uint8_t l = 0; l < kMaxLists; l++)
    if (!done[l]) pb.setCuePosition(l + 1, c.state.cues[l]);
  if (!c.state.more) return n;  // a leader from before 0.19.19 sends none of these
  for (const ShowState::Master &m : c.state.masters) node.setGroupMaster(m.group, m.level);
  node.effects().stopAll();
  for (const ShowState::Fx &f : c.state.effects) {
    if (!f.lightsKnown || f.type > static_cast<uint8_t>(EffectType::Strobe)) continue;  // (didn't fit in the frame)
    EffectSpec s;
    s.type = static_cast<EffectType>(f.type);
    s.lights = f.lights;
    s.periodMs = f.periodMs;
    s.size = f.size;
    s.spread = f.spread;
    node.startEffect(s);
  }
  node.releaseParks();
  for (uint8_t id : c.state.parked)
    if (id && c.hasSnap[id]) node.park(id, c.snap[id]);  // (its look is the park's value)
  return n;
}

Halves compareBlob(const std::string &blob, uint32_t cfgHash, uint32_t showHash) {
  Halves h;
  const size_t nl = blob.find('\n');
  if (nl == std::string::npos) return h;
  const size_t n = strtoul(blob.c_str(), nullptr, 10);
  if (nl + 1 + n > blob.size()) return h;
  h.ok = true;
  h.cfgAt = nl + 1, h.cfgLen = n;
  h.showAt = nl + 1 + n, h.showLen = blob.size() - h.showAt;
  h.settings = hash(blob.data() + h.cfgAt, h.cfgLen) != cfgHash;
  h.show = hash(blob.data() + h.showAt, h.showLen) != showHash;
  return h;
}

}  // namespace cluster
}  // namespace aether
