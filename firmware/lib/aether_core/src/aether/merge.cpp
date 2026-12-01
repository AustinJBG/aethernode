#include "merge.h"

#include <algorithm>

namespace aether {

SourceId SourceId::fromIp(const uint8_t ip[4]) {
  SourceId s;
  s.bytes[0] = 'I';
  memcpy(s.bytes + 1, ip, 4);
  return s;
}

SourceId SourceId::fixed(uint8_t tag) {
  SourceId s;
  s.bytes[0] = 'F';
  s.bytes[1] = tag;
  return s;
}

static bool sameValues(const FixtureValues &a, const FixtureValues &b) { return a == b; }

static uint8_t lerp8(uint8_t a, uint8_t b, uint32_t t, uint32_t total) {
  return static_cast<uint8_t>(a + (static_cast<int32_t>(b) - a) * static_cast<int32_t>(t) / static_cast<int32_t>(total));
}

void Merger::resize() {
  const size_t n = patch_.size();
  out_.resize(n);
  for (Source &s : sources_)
    if (s.used) s.entries.resize(n);
}

void Merger::remap(const std::vector<int> &from) {
  const size_t n = from.size();
  auto moved = [&](size_t i, size_t had) { return from[i] >= 0 && static_cast<size_t>(from[i]) < had; };
  std::vector<Out> o(n);
  for (size_t i = 0; i < n; i++)
    if (moved(i, out_.size())) o[i] = out_[static_cast<size_t>(from[i])];
  out_.swap(o);
  for (Source &s : sources_) {
    if (!s.used) continue;
    std::vector<Entry> e(n);
    for (size_t i = 0; i < n; i++)
      if (moved(i, s.entries.size())) e[i] = s.entries[static_cast<size_t>(from[i])];
    s.entries.swap(e);
  }
}

static bool isNetwork(SourceKind k) { return k == SourceKind::Sacn || k == SourceKind::ArtNet || k == SourceKind::Usb; }

int Merger::findOrAddSource(const SourceId &id, SourceKind kind, const char *name) {
  int freeSlot = -1;
  size_t network = 0;
  for (size_t i = 0; i < kMaxSources; i++) {
    if (sources_[i].used && sources_[i].id == id && sources_[i].kind == kind) return static_cast<int>(i);
    if (sources_[i].used && isNetwork(sources_[i].kind)) network++;
    if (!sources_[i].used && freeSlot < 0) freeSlot = static_cast<int>(i);
  }
  // Full: a new network source waits until one drops out (counted); the local ones always fit, as
  // there is one of each and three slots beyond the network's
  if (freeSlot < 0 || (isNetwork(kind) && network >= kNetSources)) {
    refused_++;
    return -1;
  }
  Source &s = sources_[freeSlot];
  s = Source();
  s.used = true;
  s.gen = ++nextGen_;
  s.id = id;
  s.kind = kind;
  if (name && name[0]) {
    strncpy(s.name, name, sizeof(s.name) - 1);
    s.name[sizeof(s.name) - 1] = '\0';
  } else {
    strcpy(s.name, "(unnamed)");  // A-127: a sender that leaves its name blank
  }
  switch (kind) {
    case SourceKind::Sacn: s.basePriority = 100; break;
    case SourceKind::ArtNet: s.basePriority = cfg_.artnetPriority; break;
    case SourceKind::Usb: s.basePriority = cfg_.usbPriority; break;
    case SourceKind::Playback: s.basePriority = cfg_.playbackPriority; break;
    case SourceKind::Park: s.basePriority = kParkPriority; break;
    case SourceKind::Identify: s.basePriority = kIdentifyPriority; break;
  }
  s.timesOut = kind == SourceKind::Sacn || kind == SourceKind::ArtNet || kind == SourceKind::Usb;
  s.entries.resize(patch_.size());
  return freeSlot;
}

const std::vector<uint8_t> *Merger::papFor(const Source &s, uint16_t universe, uint32_t now) const {
  for (size_t i = 0; i < s.papUniverses.size(); i++)
    if (s.papUniverses[i] == universe && now - s.papSeenMs[i] < cfg_.timeoutMs) return &s.pap[i];
  return nullptr;
}

void Merger::onUniverse(const SourceId &id, SourceKind kind, const char *name, uint16_t universe, uint8_t priority,
                        const uint8_t *slots, size_t slotCount) {
  const int si = findOrAddSource(id, kind, name);
  if (si < 0) return;
  Source &s = sources_[si];
  const uint32_t now = clock_.millis();
  s.lastSeenMs = now;
  if (kind == SourceKind::Sacn) s.basePriority = priority;
  if (s.name[0] == '\0' && name) {  // first heard through a per-address priority packet
    strncpy(s.name, name, sizeof(s.name) - 1);
    s.name[sizeof(s.name) - 1] = '\0';
  }
  const std::vector<uint8_t> *pap = papFor(s, universe, now);

  for (size_t f = 0; f < patch_.size(); f++) {
    const PatchedFixture &pf = patch_[f];
    if (pf.universe != universe) continue;
    Entry &e = s.entries[f];
    FixtureValues v;
    if (!patch_.decode(f, slots, slotCount, v)) {
      e.valid = false;  // this packet doesn't reach the fixture
      continue;
    }
    int prio = s.basePriority;
    if (pap) prio = (pf.address - 1u < pap->size()) ? (*pap)[pf.address - 1] : 0;
    if (!e.valid || !sameValues(e.v, v)) e.changedMs = now;
    e.v = v;
    e.prio = prio;
    e.seenMs = now;
    e.valid = prio > 0;
  }
}

void Merger::onPerAddressPriority(const SourceId &id, uint16_t universe, const uint8_t *prio, size_t count) {
  const int si = findOrAddSource(id, SourceKind::Sacn, nullptr);
  if (si < 0) return;
  Source &s = sources_[si];
  const uint32_t now = clock_.millis();
  const size_t n = std::min<size_t>(count, 512);
  size_t i = 0;
  while (i < s.papUniverses.size() && s.papUniverses[i] != universe) i++;
  if (i == s.papUniverses.size()) {  // a universe's first: its place, kept for the next ones
    s.papUniverses.push_back(universe);
    s.pap.emplace_back();
    s.pap.back().reserve(512);
    s.papSeenMs.push_back(now);
  }
  // Written in place: no heap per packet (A-42: a 512-byte vector each time)
  std::vector<uint8_t> &p = s.pap[i];
  p.assign(prio, prio + n);
  for (uint8_t &x : p)
    if (x > 200) x = 200;
  s.papSeenMs[i] = now;
}

void Merger::dropSource(int i) { sources_[i] = Source(); }

void Merger::onTerminated(const SourceId &id) {
  // Only an sACN source: a CID made to look like a fixed tag dropped the park or local playback (A-128)
  for (size_t i = 0; i < kMaxSources; i++)
    if (sources_[i].used && sources_[i].kind == SourceKind::Sacn && sources_[i].id == id) dropSource(static_cast<int>(i));
}

static uint8_t tagFor(SourceKind k) { return static_cast<uint8_t>(k); }

void Merger::setDirect(SourceKind kind, size_t fixture, const FixtureValues &v) {
  if (fixture >= patch_.size()) return;
  const char *name = kind == SourceKind::Park       ? "park"
                     : kind == SourceKind::Playback ? "local"
                     : kind == SourceKind::Identify ? "identify"
                                                    : "direct";
  const int si = findOrAddSource(SourceId::fixed(tagFor(kind)), kind, name);
  if (si < 0) return;
  Source &s = sources_[si];
  if (kind == SourceKind::Playback) s.basePriority = cfg_.playbackPriority;  // can change live
  const uint32_t now = clock_.millis();
  Entry &e = s.entries[fixture];
  if (!e.valid || !sameValues(e.v, v)) e.changedMs = now;
  e.v = v;
  e.prio = s.basePriority;
  e.seenMs = now;
  e.valid = true;
}

void Merger::releaseDirect(SourceKind kind, size_t fixture) {
  for (Source &s : sources_)
    if (s.used && s.kind == kind && s.id == SourceId::fixed(tagFor(kind)) && fixture < s.entries.size())
      s.entries[fixture].valid = false;
}

void Merger::releaseAll(SourceKind kind) {
  for (size_t i = 0; i < kMaxSources; i++)
    if (sources_[i].used && sources_[i].kind == kind && sources_[i].id == SourceId::fixed(tagFor(kind)))
      dropSource(static_cast<int>(i));
}

bool Merger::entryLive(const Source &s, const Entry &e, uint32_t now) const {
  if (!e.valid) return false;
  return !s.timesOut || now - e.seenMs < cfg_.timeoutMs;
}

bool Merger::tick() {
  const uint32_t now = clock_.millis();
  if (out_.size() != patch_.size()) resize();

  // Forget network sources silent for longer than the timeout
  for (size_t i = 0; i < kMaxSources; i++)
    if (sources_[i].used && sources_[i].timesOut && now - sources_[i].lastSeenMs >= cfg_.timeoutMs)
      dropSource(static_cast<int>(i));

  bool changed = false;
  for (size_t f = 0; f < out_.size(); f++) {
    Out &o = out_[f];
    int best = -1, bestPrio = -1;
    uint32_t bestChanged = 0;
    uint8_t htpDim = 0;
    for (size_t i = 0; i < kMaxSources; i++) {
      Source &s = sources_[i];
      if (!s.used || f >= s.entries.size()) continue;
      Entry &e = s.entries[f];
      if (!entryLive(s, e, now)) continue;
      // A value unchanged for longer than 2^30 ms (12.4 days) reads as changed 2^30 ms ago, so the
      // latest-change comparison below stays inside 32 bits (A-130: after 24.8 days unchanged, a
      // power-up look beat the console's newer change on an equal priority)
      if (now - e.changedMs > kOldMs) e.changedMs = now - kOldMs;
      if (e.prio > bestPrio) {
        best = static_cast<int>(i), bestPrio = e.prio, bestChanged = e.changedMs, htpDim = e.v.dim;
      } else if (e.prio == bestPrio) {
        const int32_t d = static_cast<int32_t>(e.changedMs - bestChanged);
        // Latest change wins; on an exact tie keep the current controller, so it doesn't flap
        if (d > 0 || (d == 0 && static_cast<int>(i) == o.controller)) best = static_cast<int>(i), bestChanged = e.changedMs;
        htpDim = std::max(htpDim, e.v.dim);
      }
    }

    if (best < 0) {
      // Nothing controls it: hold last look
      o.controller = -1;
      o.fading = false;
    } else {
      FixtureValues target = sources_[best].entries[f].v;
      if (cfg_.htpDimmer && bestPrio < kParkPriority) target.dim = htpDim;
      if (best != o.controller || sources_[best].gen != o.controllerGen) {
        // A new source takes over (or one takes over a held look): crossfade from what's showing,
        // unless it's a local source taking over because it just changed (a fader, a GO, a park:
        // it brings its own fade), or the light is coming back from Flash
        const Source &nb = sources_[best];
        const bool local = nb.kind == SourceKind::Playback || nb.kind == SourceKind::Park || nb.kind == SourceKind::Identify;
        const bool snap = (local && now - nb.entries[f].changedMs <= 50) ||  // changed this loop or the last few
                          (o.controller >= 0 && o.controllerKind == SourceKind::Identify);
        o.fadeFrom = o.merged;
        o.fadeStartMs = now;
        o.fading = cfg_.crossfadeMs > 0 && !snap;
        o.controller = best;
        o.controllerGen = nb.gen;
        o.controllerKind = nb.kind;
      }
      FixtureValues m = target;
      if (o.fading) {
        const uint32_t t = now - o.fadeStartMs;
        if (t >= cfg_.crossfadeMs) {
          o.fading = false;
        } else {
          m.dim = lerp8(o.fadeFrom.dim, target.dim, t, cfg_.crossfadeMs);
          m.r = lerp8(o.fadeFrom.r, target.r, t, cfg_.crossfadeMs);
          m.g = lerp8(o.fadeFrom.g, target.g, t, cfg_.crossfadeMs);
          m.b = lerp8(o.fadeFrom.b, target.b, t, cfg_.crossfadeMs);
          m.w = lerp8(o.fadeFrom.w, target.w, t, cfg_.crossfadeMs);
          const float tf = static_cast<float>(t) / static_cast<float>(cfg_.crossfadeMs);
          m.ct = fadeWhite(o.fadeFrom.ct, target.ct, tf);
          m.gm = fadeWhite(o.fadeFrom.gm, target.gm, tf);
        }
      }
      o.merged = m;
    }

    // Effects over the look (park and identify hold still), then submaster, grand master and
    // blackout over every source (park included)
    const FixtureValues fin = finish(f, o.merged, now);
    if (!sameValues(fin, o.finalV)) changed = true;
    o.finalV = fin;
  }
  return changed;
}

FixtureValues Merger::finish(size_t f, FixtureValues fin, uint32_t now) const {
  if (f >= out_.size()) return fin;
  const Out &o = out_[f];
  const bool held = o.controller >= 0 && (o.controllerKind == SourceKind::Park || o.controllerKind == SourceKind::Identify);
  if (fx_ && fx_->any() && !held && f < patch_.size()) fx_->apply(patch_[f].lightId, fin, now);
  fin.dim = blackout_ ? 0 : static_cast<uint8_t>((static_cast<uint32_t>(fin.dim) * gm_ * o.sub + 32512) / 65025);
  return fin;
}

const char *Merger::controller(size_t fixture) const {
  const int c = out_[fixture].controller;
  return c >= 0 ? sources_[c].name : "";
}

SourceKind Merger::controllerKind(size_t fixture) const {
  const int c = out_[fixture].controller;
  return c >= 0 ? sources_[c].kind : SourceKind::Sacn;
}

bool Merger::parked(size_t fixture) const {
  // Parked even while Flash is showing over it
  for (const Source &s : sources_)
    if (s.used && s.kind == SourceKind::Park && fixture < s.entries.size() && s.entries[fixture].valid) return true;
  return false;
}

size_t Merger::sourceViews(SourceView *out, size_t cap) const {
  const uint32_t now = clock_.millis();
  size_t n = 0;
  for (const Source &s : sources_) {
    if (!s.used || n >= cap) continue;
    SourceView v{s.name, s.kind, s.basePriority, 0};
    for (const Entry &e : s.entries) v.fixtures += entryLive(s, e, now) ? 1 : 0;
    if (v.fixtures == 0 && !s.timesOut) continue;  // a local source with nothing to say
    out[n++] = v;
  }
  return n;
}

size_t Merger::activeSources() const {
  size_t n = 0;
  for (const Source &s : sources_) n += s.used ? 1 : 0;
  return n;
}

}  // namespace aether
