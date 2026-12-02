#include "restart_keep.h"

#include <cstring>

namespace aether {
namespace keep {

namespace {

// "AKP1", the firmware (4), the length after the head (2), the check (4): FNV-1a over the
// firmware, the length and the rest
constexpr uint8_t kMark[4] = {'A', 'K', 'P', '1'};
constexpr size_t kHead = 14;
constexpr size_t kLook = 9;  // light ID, dim, r, g, b, w, ct, gm, fx

void put16(uint8_t *p, uint16_t v) { p[0] = static_cast<uint8_t>(v >> 8), p[1] = static_cast<uint8_t>(v); }
void put32(uint8_t *p, uint32_t v) { put16(p, static_cast<uint16_t>(v >> 16)), put16(p + 2, static_cast<uint16_t>(v)); }
uint16_t get16(const uint8_t *p) { return static_cast<uint16_t>(p[0] << 8 | p[1]); }
uint32_t get32(const uint8_t *p) { return static_cast<uint32_t>(get16(p)) << 16 | get16(p + 2); }

uint32_t check(const uint8_t *b, size_t len) {
  return cluster::hash(reinterpret_cast<const char *>(b + 4), 6) ^
         cluster::hash(reinterpret_cast<const char *>(b + kHead), len) * 31u;
}

}  // namespace

size_t save(const Playback &pb, NodeCore &node, const NodeConfig &cfg, uint32_t firmware, uint8_t *out, size_t cap) {
  // The fixed part: the schedule's minute (4), master, blackout, the cue lists' places (2 each),
  // the lights asleep (32)
  constexpr size_t kFixed = 4 + 2 + 2 * cluster::kMaxLists + 32;
  if (cap < kHead + kFixed + 2 + cluster::kTimingMax + 1 + 2) return 0;
  const cluster::ShowState st = cluster::stateOf(pb, node, cfg);
  uint8_t *p = out + kHead;
  put32(p, static_cast<uint32_t>(pb.lastScheduleKey())), p += 4;
  *p++ = st.master;
  *p++ = st.blackout ? 1 : 0;
  for (size_t l = 0; l < cluster::kMaxLists; l++) put16(p, static_cast<uint16_t>(st.cues[l])), p += 2;
  uint8_t *asleep = p;
  memset(asleep, 0, 32), p += 32;
  const size_t tn = cluster::encodeTiming(cluster::timingOf(pb), p + 2);
  put16(p, static_cast<uint16_t>(tn)), p += 2 + tn;
  // Each controlled light's look (before the masters), as the cluster's next leader holds it
  const Merger &m = node.merger();
  uint8_t *count = p++;
  *count = 0;
  for (const FixtureConfig &f : cfg.fixtures) {
    const int i = node.patch().indexOfLight(f.lightId);
    if (!f.lightId || i < 0 || static_cast<size_t>(i) >= m.fixtureCount()) continue;
    if (node.asleep(f.lightId)) asleep[f.lightId >> 3] |= static_cast<uint8_t>(1u << (f.lightId & 7));
    if (!m.controlled(static_cast<size_t>(i))) continue;  // (nothing live: the bulb is left as it is)
    if (static_cast<size_t>(p - out) + kLook + 2 > cap || *count == 255) return 0;
    const FixtureValues &v = m.merged(static_cast<size_t>(i));
    p[0] = f.lightId, p[1] = v.dim, p[2] = v.r, p[3] = v.g, p[4] = v.b, p[5] = v.w, p[6] = v.ct, p[7] = v.gm, p[8] = v.fx;
    p += kLook;
    ++*count;
  }
  // The submasters, effects and parks: what fits (the frame's own format says when it was cut)
  const size_t room = cap - static_cast<size_t>(p - out) - 2;
  const size_t mn = cluster::encodeStateMore(st, p + 2, room > 65535 ? 65535 : room);
  put16(p, static_cast<uint16_t>(mn)), p += 2 + mn;
  const size_t len = static_cast<size_t>(p - out) - kHead;
  memcpy(out, kMark, 4);
  put32(out + 4, firmware);
  put16(out + 8, static_cast<uint16_t>(len));
  put32(out + 10, check(out, len));
  return kHead + len;
}

bool decode(const uint8_t *b, size_t cap, uint32_t firmware, Snapshot &s) {
  if (cap < kHead || memcmp(b, kMark, 4) != 0 || get32(b + 4) != firmware) return false;
  const size_t len = get16(b + 8);
  if (kHead + len > cap || get32(b + 10) != check(b, len)) return false;
  Snapshot t;
  const uint8_t *p = b + kHead, *end = p + len;
  auto have = [&](size_t k) { return static_cast<size_t>(end - p) >= k; };
  if (!have(4 + 2 + 2 * cluster::kMaxLists + 32 + 2)) return false;
  t.scheduleKey = static_cast<int32_t>(get32(p)), p += 4;
  t.carry.state.master = *p++;
  t.carry.state.blackout = *p++ & 1;
  for (size_t l = 0; l < cluster::kMaxLists; l++) t.carry.state.cues[l] = static_cast<int16_t>(get16(p)), p += 2;
  for (int k = 0; k < 32; k++, p++)
    for (int bit = 0; bit < 8; bit++)
      if (*p >> bit & 1) t.asleep[(k * 8 + bit) >> 5] |= 1u << ((k * 8 + bit) & 31);
  const size_t tn = get16(p);
  p += 2;
  if (!have(tn) || (tn && !cluster::decodeTiming(p, tn, t.carry.timing))) return false;
  p += tn;
  if (!have(1)) return false;
  for (uint8_t n = *p++; n; n--) {
    if (!have(kLook)) return false;
    FixtureValues v;
    v.dim = p[1], v.r = p[2], v.g = p[3], v.b = p[4], v.w = p[5], v.ct = p[6], v.gm = p[7], v.fx = p[8];
    if (p[0]) t.carry.snap[p[0]] = v, t.carry.hasSnap[p[0]] = true;
    p += kLook;
  }
  if (!have(2)) return false;
  const size_t mn = get16(p);
  p += 2;
  if (!have(mn) || !cluster::decodeStateMore(p, mn, t.carry.state)) return false;
  s = t;
  return true;
}

void forget(uint8_t *b, size_t cap) {
  if (cap >= 4) memset(b, 0, 4);
}

size_t restore(const Snapshot &s, uint32_t now, Playback &pb, NodeCore &node) {
  cluster::Carry c = s.carry;
  const uint32_t at = now ? now : 1;  // (taken as just heard: the times left are as they were)
  c.snapAt = c.stateAt = c.timingAt = at;
  const size_t n = cluster::takeOver(c, at, pb, node);
  pb.setLastScheduleKey(s.scheduleKey);
  for (int id = 1; id < 256; id++)
    if (s.asleep[id >> 5] >> (id & 31) & 1u) node.holdAsleep(static_cast<uint8_t>(id));
  return n;
}

}  // namespace keep
}  // namespace aether
