#include "cluster.h"

#include <algorithm>
#include <cstring>

namespace aether {
namespace cluster {

namespace {

void put16(uint8_t *p, uint16_t v) {
  p[0] = v >> 8;
  p[1] = v & 0xFF;
}
void put32(uint8_t *p, uint32_t v) {
  for (int i = 0; i < 4; i++) p[i] = static_cast<uint8_t>(v >> (24 - 8 * i));
}
void put48(uint8_t *p, uint64_t v) {
  for (int i = 0; i < 6; i++) p[i] = static_cast<uint8_t>(v >> (40 - 8 * i));
}
uint16_t get16(const uint8_t *p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }
uint32_t get32(const uint8_t *p) {
  return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) | (p[2] << 8) | p[3];
}
uint64_t get48(const uint8_t *p) {
  uint64_t v = 0;
  for (int i = 0; i < 6; i++) v = (v << 8) | p[i];
  return v;
}

void putVersion(uint8_t *p, const Version &v) {
  put32(p, v.counter);
  put48(p + 4, v.origin);
}
Version getVersion(const uint8_t *p) {
  Version v;
  v.counter = get32(p);
  v.origin = get48(p + 4);
  return v;
}

void makeNonce(uint8_t n[13], uint64_t src, uint32_t counter, uint8_t type) {
  put48(n, src);
  put32(n + 6, counter);
  n[10] = type;
  n[11] = n[12] = 0;
}

size_t chunkCount(size_t total) { return total ? (total + kChunkData - 1) / kChunkData : 1; }

}  // namespace

uint64_t macId(const uint8_t mac[6]) { return get48(mac); }
void idMac(uint64_t id, uint8_t mac[6]) { put48(mac, id); }

uint32_t hash(const char *p, size_t n) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < n; i++) {
    h ^= static_cast<unsigned char>(p[i]);
    h *= 16777619u;
  }
  return h;
}
uint32_t hash(const std::string &s) { return hash(s.data(), s.size()); }

void Core::setSelf(uint64_t id, const std::string &name, uint8_t priority, uint16_t sidusAddr) {
  self_.id = id;
  self_.name = name.substr(0, 32);
  self_.priority = priority;
  self_.sidusAddr = sidusAddr;
}

void Core::setActive(bool on) {
  if (on == active_) return;
  active_ = on;
  members_.clear();
  seen_.clear();
  peers_.clear();
  others_.clear();
  stale_.clear();
  if (on) {
    session_ = crypto_.random32() | 1;  // a new one each time (never 0: "none")
    ctlSeq_ = static_cast<uint16_t>(crypto_.random32());  // and commands numbered from anywhere (A-123)
  }
  rxCount_ = rxHave_ = 0;
  rxVersion_ = Version();
  passesLeft_ = 0;
  lastHelloMs_ = 0;
  leading_ = false;  // a node that has just joined listens for a leader first
  alone_ = false;
  notAloneSinceMs_ = 0;
  activeSinceMs_ = clock_.millis();
}

void Core::setShared(const Version &v, const std::string &blob) {
  // Another node's version, taken while we were still sending ours: stop sending (what was left
  // went out under the new number with our text)
  if (v.origin != self_.id) passesLeft_ = 0;
  version_ = v;
  blob_ = blob;
  blobDropped_ = false;
}

void Core::setShared(const Version &v, std::string &&blob) {
  if (v.origin != self_.id) passesLeft_ = 0;
  version_ = v;
  blob_ = std::move(blob);
  blobDropped_ = false;
}

bool Core::behind() const {
  if (received_ || (rxCount_ && rxHave_ < rxCount_ && version_ < rxVersion_)) return true;
  for (const Member &m : members_)
    if (version_ < m.version) return true;
  return false;
}

void Core::refuse(const Version &v) {
  refused_ = v;
  refusedAtMs_ = clock_.millis();
  hasRefused_ = true;
  // What was collected of it goes too
  if (rxVersion_ == v) {
    std::string().swap(rx_);
    std::vector<bool>().swap(rxGot_);
    rxCount_ = rxHave_ = 0;
    rxVersion_ = Version();
  }
  if (received_ && receivedVersion_ == v) {
    received_ = false;
    std::string().swap(receivedBlob_);
  }
}

bool Core::refused(const Version &v) const {
  return hasRefused_ && refused_ == v && clock_.millis() - refusedAtMs_ < kRefuseMs;
}

bool Core::takeTooBig(Version &v, size_t &bytes) {
  if (!hasTooBig_) return false;
  hasTooBig_ = false;
  v = tooBig_;
  bytes = tooBigBytes_;
  return true;
}

void Core::localChange(const std::string &blob) {
  uint32_t top = version_.counter;
  for (const Member &m : members_) top = std::max(top, m.version.counter);
  version_.counter = top + 1;
  version_.origin = self_.id;
  blob_ = blob;
  blobDropped_ = false;
  sendIndex_ = 0;
  passesLeft_ = 2;  // twice: broadcasts aren't acknowledged
  lastHelloMs_ = 0;  // tell everyone now
}

bool Core::takeReceived(Version &v, std::string &blob) {
  if (!received_) return false;
  received_ = false;
  v = receivedVersion_;
  blob.swap(receivedBlob_);
  receivedBlob_.clear();
  return true;
}

bool Core::sendFrame(Type t, const uint8_t *body, size_t n) {
  if (n > kMaxBody) return false;
  uint8_t f[kMaxFrame];
  f[0] = kMagic0;
  f[1] = kMagic1;
  f[2] = format_;
  f[3] = static_cast<uint8_t>(t);
  const uint32_t c = counter_++;
  put32(f + 4, c);
  uint8_t nonce[13];
  makeNonce(nonce, self_.id, c, f[3]);
  if (!crypto_.seal(nonce, body, n, f + kHeader)) return false;
  out_++;
  return radio_.send(f, kHeader + n + kTag);
}

// Hello: ID (6), priority, Sidus address (2), version (10), uptime (4), IPv4 (4), OSC port (2),
// name length, name
constexpr size_t kHelloHead = 30;
// ... then (0.19.16) who leads, as the last 6 bytes: a mark, flags (bit 0: I lead), term (4).
// Firmware before that ignores them: the mark can't be read as a count of battery lights.
constexpr size_t kLeadBytes = 6;
constexpr uint8_t kLeadMark = 0xE1;
constexpr uint8_t kLeadSessions = 4;  // flags bit 2 (0.22.2): I send Session frames, take my frames only once I echo yours
constexpr uint8_t kLeadSettling = 8;  // flags bit 3 (0.23.0): I'm still listening, don't count on me to send to lights yet

// Where a Hello's lead block starts (after the name, the health and the battery lights), or 0 if it
// has none (firmware before 0.19.16). The caller has checked n >= kHelloHead + b[29].
static size_t leadAt(const uint8_t *b, size_t n) {
  size_t at = kHelloHead + b[29];
  if (n >= at + kHealthBytes) {
    at += kHealthBytes;
    if (n > at && b[at] <= kMaxBatteries && n >= at + 1 + 4u * b[at]) at += 1 + 4u * b[at];
  }
  return n == at + kLeadBytes && b[at] == kLeadMark ? at : 0;
}

// Session: format (1), this run's session (4), how many follow (1), the sessions heard (4 each)
constexpr uint8_t kSessionFormat = 1;
constexpr size_t kSessionHead = 6;
constexpr size_t kMaxEcho = 2 * kMaxMembers;

// ... then (0.23.0) how many follow (1), and for each: a node's ID (6) and the last frame counter
// we had from it (4). Older firmware reads only as many sessions as the count says.
constexpr size_t kMaxStale = 4, kStaleEntry = 10;

void Core::sendSession() {
  if (!active_ || legacy_ || !session_) return;
  uint8_t b[kSessionHead + 4 * kMaxEcho + 1 + kStaleEntry * kMaxStale];
  b[0] = kSessionFormat;
  put32(b + 1, session_);
  size_t k = 0;
  const uint32_t now = clock_.millis();
  for (const Peer &p : peers_)
    if (k < kMaxEcho && now - p.heardMs < kPeerSessionMs) put32(b + kSessionHead + 4 * k++, p.session);
  b[5] = static_cast<uint8_t>(k);
  size_t n = kSessionHead + 4 * k;
  // A node counting from the bottom again (its stored counter was wiped): where to go on from
  size_t m = 0;
  uint8_t *count = b + n++;
  for (const Stale &s : stale_)
    if (m < kMaxStale && now - s.atMs < kPeerSessionMs) {
      put48(b + n, s.id);
      put32(b + n + 6, s.counter);
      n += kStaleEntry, m++;
    }
  *count = static_cast<uint8_t>(m);
  sendFrame(Type::Session, b, m ? n : n - 1);
}

// Learns the sender's session and says whether it echoes ours
bool Core::handleSession(uint64_t from, uint32_t c, const uint8_t *b, size_t n) {
  if (legacy_ || n < kSessionHead || b[0] != kSessionFormat) return false;
  const uint32_t s = get32(b + 1);
  const size_t k = std::min<size_t>(b[5], (n - kSessionHead) / 4);
  bool echoed = false;
  for (size_t i = 0; i < k; i++) echoed |= get32(b + kSessionHead + 4 * i) == session_;
  // The counter we're to go on from, if it says one for us. Taken from a frame we can open even
  // when we don't take the sender's frames yet: going up is always safe, and a recording can only
  // say a counter this node really had.
  const size_t at = kSessionHead + 4 * static_cast<size_t>(b[5]);
  if (k == b[5] && n > at) {
    const size_t m = std::min<size_t>(b[at], (n - at - 1) / kStaleEntry);
    for (size_t i = 0; i < m; i++) {
      const uint8_t *e = b + at + 1 + kStaleEntry * i;
      if (get48(e) == self_.id && get32(e + 6) >= counter_) counter_ = get32(e + 6) + 16;
    }
  }
  // Only its newest frame says its session: an old one played back can't take its place
  const uint32_t now = clock_.millis();
  auto p = std::find_if(peers_.begin(), peers_.end(), [&](const Peer &x) { return x.id == from; });
  bool fresh = false;
  if (p == peers_.end()) {
    if (peers_.size() >= kMaxEcho)
      peers_.erase(std::min_element(peers_.begin(), peers_.end(), [&](const Peer &x, const Peer &y) {
        return now - x.heardMs > now - y.heardMs;  // the one heard longest ago
      }));
    peers_.push_back({from, s, c, now});
    fresh = true;
  } else if (c > p->counter) {
    fresh = p->session != s;
    p->session = s, p->counter = c, p->heardMs = now;
  }
  // A session we didn't know (a node starting, or restarted): echo it now, so that node can take
  // our frames at once rather than at our next Hello
  if (fresh && s) sendSession();
  return echoed && s;
}

uint32_t Core::peerSession(uint64_t id) const {
  for (const Peer &p : peers_)
    if (p.id == id) return p.session;
  return 0;
}

void Core::sendHello() {
  uint8_t b[kHelloHead + 32 + kHealthBytes + 1 + 4 * kMaxBatteries + kLeadBytes];
  put48(b, self_.id);
  b[6] = self_.priority;
  put16(b + 7, self_.sidusAddr);
  putVersion(b + 9, version_);
  put32(b + 19, clock_.millis() / 1000);
  put32(b + 23, self_.ip);
  put16(b + 27, self_.oscPort);
  const size_t nl = std::min<size_t>(self_.name.size(), 32);
  b[29] = static_cast<uint8_t>(nl);
  memcpy(b + kHelloHead, self_.name.data(), nl);
  // Health, after the name
  uint8_t *h = b + kHelloHead + nl;
  const Health &s = self_.health;
  h[0] = static_cast<uint8_t>(static_cast<uint8_t>(s.link) | (s.updating ? 0x80 : 0));
  h[1] = static_cast<uint8_t>(s.wifiRssi);
  put16(h + 2, s.heapKB);
  h[4] = s.resetReason;
  put16(h + 5, s.crashes);
  size_t n = kHelloHead + nl + (s.known ? kHealthBytes : 0);
  if (s.known && !s.batteries.empty()) {  // then the battery lights: count, then 4 bytes each
    // More than fit: eight in each Hello, in turn (the ninth on used never to reach older nodes)
    const size_t all = s.batteries.size(), c = std::min(all, kMaxBatteries);
    if (batteryAt_ >= all) batteryAt_ = 0;
    const size_t from = batteryAt_;
    batteryAt_ = all > c ? (batteryAt_ + c) % all : 0;
    b[n++] = static_cast<uint8_t>(c);
    for (size_t i = 0; i < c; i++) {
      const LightBattery &l = s.batteries[(from + i) % all];
      b[n++] = l.light;
      b[n++] = static_cast<uint8_t>((l.pct > 100 ? 100 : l.pct) | (l.cable ? 0x80 : 0));
      put16(b + n, l.minutes);
      n += 2;
    }
  }
  if (!legacy_) {
    b[n++] = kLeadMark;
    b[n++] = static_cast<uint8_t>((leading_ ? 1 : 0) | (alone_ ? 2 : 0) | kLeadSessions | (settling_ ? kLeadSettling : 0));
    put32(b + n, term_);
    n += 4;
  }
  // The Session first: a node that has just started then takes this Hello at once
  sendSession();
  sendFrame(Type::Hello, b, n);
  sendBattery();
}

// Battery (0.23.0, A-125): format (1), count (1), then each light: ID, percent (top bit: on cable),
// minutes left (2), the reading's age in seconds (2). Every light, where a Hello has room for 8.
void Core::sendBattery() {
  const std::vector<LightBattery> &bs = self_.health.batteries;
  if (!active_ || legacy_ || !self_.health.known || bs.empty()) return;
  uint8_t b[2 + kBatteryEntry * kMaxBatteryFrame];
  const size_t c = std::min(bs.size(), kMaxBatteryFrame);
  b[0] = 1;
  b[1] = static_cast<uint8_t>(c);
  for (size_t i = 0; i < c; i++) {
    uint8_t *e = b + 2 + kBatteryEntry * i;
    e[0] = bs[i].light;
    e[1] = static_cast<uint8_t>((bs[i].pct > 100 ? 100 : bs[i].pct) | (bs[i].cable ? 0x80 : 0));
    put16(e + 2, bs[i].minutes);
    put16(e + 4, bs[i].ageS);
  }
  sendFrame(Type::Battery, b, 2 + kBatteryEntry * c);
}

void Core::handleBattery(uint64_t from, const uint8_t *b, size_t n) {
  Member *m = member(from);
  if (!m || n < 2 || b[0] != 1 || n < 2 + kBatteryEntry * static_cast<size_t>(b[1])) return;
  m->health.batteries.clear();
  for (size_t i = 0; i < b[1]; i++) {
    const uint8_t *e = b + 2 + kBatteryEntry * i;
    LightBattery l;
    l.light = e[0], l.pct = e[1] & 0x7F, l.cable = (e[1] & 0x80) != 0;
    l.minutes = get16(e + 2), l.ageS = get16(e + 4);
    m->health.batteries.push_back(l);
  }
  m->batteriesAtMs = clock_.millis() | 1;
}

// A Hello in another format (see cluster.h): sealed as ours are, so a member on other firmware
void Core::handleOtherFormat(uint64_t from, const uint8_t *f, size_t n) {
  if (from == self_.id || static_cast<Type>(f[3]) != Type::Hello || member(from)) return;
  const uint32_t c = get32(f + 4);
  uint8_t nonce[13], body[kMaxBody];
  makeNonce(nonce, from, c, f[3]);
  const size_t bn = n - kHeader - kTag;
  if (!crypto_.open(nonce, f + kHeader, n - kHeader, body)) {
    rejected_++;  // another cluster's
    return;
  }
  if (bn < kHelloHead || get48(body) != from || bn < kHelloHead + body[29]) return;
  // The format byte isn't sealed: a recording of a frame we've had, sent with another one, isn't new
  for (const Seen &s : seen_)
    if (s.id == from && c <= s.counter) return;
  const uint32_t now = clock_.millis();
  auto it = std::find_if(others_.begin(), others_.end(), [&](const OtherFormat &o) { return o.id == from; });
  if (it == others_.end()) {
    if (others_.size() >= kMaxMembers) others_.erase(others_.begin());
    others_.push_back(OtherFormat());
    it = others_.end() - 1;
    it->id = from;
  } else if (c <= it->counter) {
    return;
  }
  it->format = f[2];
  it->counter = c;
  it->heardMs = now;
  it->name.assign(reinterpret_cast<const char *>(body + kHelloHead), body[29]);
}

std::vector<OtherFormat> Core::otherFormats() const {
  std::vector<OtherFormat> r;
  const uint32_t now = clock_.millis();
  for (const OtherFormat &o : others_)
    if (now - o.heardMs <= kMemberTimeoutMs) r.push_back(o);
  return r;
}

bool Core::yielding() const {
  const uint32_t now = clock_.millis();
  for (const OtherFormat &o : others_)
    if (o.format < format_ && now - o.heardMs <= kMemberTimeoutMs) return true;
  return false;
}

Member *Core::member(uint64_t id) {
  for (Member &m : members_)
    if (m.id == id) return &m;
  return nullptr;
}

const Member *Core::member(uint64_t id) const {
  for (const Member &m : members_)
    if (m.id == id) return &m;
  return nullptr;
}

bool Core::sendOutput(bool snapshot, const LightValue *v, size_t n) {
  if (!active_ || n > kMaxOutputEntries) return false;
  bool fx = false, fire = false;
  for (size_t i = 0; i < n; i++) fx |= v[i].v.fx != 0, fire |= v[i].fire != 0;
  // Effects and fire counts take a byte more per light each: fewer fit, so it may take two frames
  const size_t fit = (kMaxBody - kOutputHead) / (kOutputEntry + (fx ? 1 : 0) + (fire ? 1 : 0));
  if (n > fit) return sendOutput(snapshot, v, fit) && sendOutput(snapshot, v + fit, n - fit);
  uint8_t b[kMaxBody];
  b[0] = (snapshot ? 1 : 0) | (fx ? kOutputHasFx : 0) | (fire ? kOutputHasFire : 0);
  b[1] = static_cast<uint8_t>(n);
  for (size_t i = 0; i < n; i++) {
    uint8_t *e = b + kOutputHead + i * kOutputEntry;
    e[0] = v[i].lightId, e[1] = v[i].v.dim, e[2] = v[i].v.r, e[3] = v[i].v.g, e[4] = v[i].v.b, e[5] = v[i].v.w;
    e[6] = v[i].v.ct, e[7] = v[i].v.gm;
  }
  size_t len = kOutputHead + n * kOutputEntry;
  if (fx)
    for (size_t i = 0; i < n; i++) b[len++] = v[i].v.fx;
  if (fire)
    for (size_t i = 0; i < n; i++) b[len++] = v[i].fire;
  return sendFrame(Type::Output, b, len);
}

// State: cues (2 each), master, flags (1 = blackout), programmer count, editing (2)
constexpr size_t kStateLen = 2 * kMaxLists + 5;

// After them (0.19.19): flags (1 = cut short), then three lists, each with its count first:
// submasters (group, level), effects (id, type, period ms (2), size, spread, lights or 255 = not
// listed, the light IDs) and parked light IDs.
size_t encodeStateMore(const ShowState &s, uint8_t *out, size_t cap) {
  size_t n = 1;
  bool cut = false;
  // Every effect's id and settings go before anything that can be left out (its lights, the
  // parked lights): a member's page can always stop an effect it's shown.
  const size_t fxN = s.effects.size() > 255 ? 255 : s.effects.size();
  const size_t keep = 2 + 7 * fxN;  // the two counts still to come, and the effects
  if (cap < 2 + keep) return 0;
  uint8_t *count = out + n++;
  *count = 0;
  for (const ShowState::Master &m : s.masters) {
    if (n + 2 + keep > cap || *count == 255) {
      cut = true;
      break;
    }
    out[n++] = m.group, out[n++] = m.level;
    ++*count;
  }
  count = out + n++;
  *count = 0;
  for (size_t i = 0; i < fxN; i++) {
    const ShowState::Fx &f = s.effects[i];
    const size_t after = 7 * (fxN - i - 1) + 1;  // the effects still to come, and the last count
    const bool lights = f.lightsKnown && f.lights.size() < 255 && n + 7 + f.lights.size() + after <= cap;
    if (!lights) cut = true;
    out[n++] = f.id, out[n++] = f.type;
    put16(out + n, f.periodMs), n += 2;
    out[n++] = f.size, out[n++] = f.spread;
    out[n++] = lights ? static_cast<uint8_t>(f.lights.size()) : 255;
    if (lights)
      for (uint8_t id : f.lights) out[n++] = id;
    ++*count;
  }
  count = out + n++;
  *count = 0;
  for (uint8_t id : s.parked) {
    if (n + 1 > cap || *count == 255) {
      cut = true;
      break;
    }
    out[n++] = id;
    ++*count;
  }
  out[0] = cut || s.cut || fxN < s.effects.size() ? 1 : 0;
  return n;
}

bool decodeStateMore(const uint8_t *b, size_t n, ShowState &s) {
  ShowState t;
  size_t i = 0;
  auto have = [&](size_t k) { return i + k <= n; };
  if (!have(2)) return false;
  t.cut = b[i++] & 1;
  for (uint8_t c = b[i++]; c; c--) {
    if (!have(2)) return false;
    ShowState::Master m;
    m.group = b[i++], m.level = b[i++];
    t.masters.push_back(m);
  }
  if (!have(1)) return false;
  for (uint8_t c = b[i++]; c; c--) {
    if (!have(7)) return false;
    ShowState::Fx f;
    f.id = b[i++], f.type = b[i++];
    f.periodMs = get16(b + i), i += 2;
    f.size = b[i++], f.spread = b[i++];
    const uint8_t k = b[i++];
    f.lightsKnown = k != 255;
    if (f.lightsKnown) {
      if (!have(k)) return false;
      f.lights.assign(b + i, b + i + k);
      i += k;
    }
    t.effects.push_back(f);
  }
  if (!have(1)) return false;
  const uint8_t c = b[i++];
  if (!have(c)) return false;
  t.parked.assign(b + i, b + i + c);
  s.more = true;
  s.cut = t.cut;
  s.masters = std::move(t.masters);
  s.effects = std::move(t.effects);
  s.parked = std::move(t.parked);
  return true;
}

bool Core::sendState(const ShowState &s) {
  if (!active_) return false;
  uint8_t b[kMaxBody];
  for (size_t i = 0; i < kMaxLists; i++) put16(b + 2 * i, static_cast<uint16_t>(s.cues[i]));
  uint8_t *p = b + 2 * kMaxLists;
  p[0] = s.master;
  p[1] = s.blackout ? 1 : 0;
  p[2] = s.programmer;
  put16(p + 3, s.editing);
  return sendFrame(Type::State, b, kStateLen + encodeStateMore(s, b + kStateLen, kMaxBody - kStateLen));
}

// Timing: format (1), the fading look (2) and its time left (4), how many lists follow (1), then each:
// list, flags (1 = follows, 2 = a cue waits for its delay), cue (2), the waiting cue (2), and the
// fade's, the follow's and the delay's time left (4 each, ms)
constexpr size_t kTimingHead = 8, kTimingEntry = 18;
static_assert(kTimingHead + kTimingEntry * kMaxLists <= kMaxBody, "Timing: one frame");

static_assert(kTimingHead + kTimingEntry * kMaxLists == kTimingMax, "kTimingMax");

bool Core::sendTiming(const Timing &t) {
  if (!active_) return false;
  uint8_t b[kTimingMax];
  return sendFrame(Type::Timing, b, encodeTiming(t, b));
}

size_t encodeTiming(const Timing &t, uint8_t *b) {
  b[0] = 1;
  put16(b + 1, t.scene);
  put32(b + 3, t.sceneLeftMs);
  size_t k = 0;
  for (const CueTiming &c : t.lists) {
    if (k == kMaxLists) break;
    uint8_t *e = b + kTimingHead + kTimingEntry * k++;
    e[0] = c.list;
    e[1] = static_cast<uint8_t>((c.follow ? 1 : 0) | (c.pending >= 0 ? 2 : 0));
    put16(e + 2, static_cast<uint16_t>(c.cue));
    put16(e + 4, static_cast<uint16_t>(c.pending));
    put32(e + 6, c.fadeLeftMs);
    put32(e + 10, c.followLeftMs);
    put32(e + 14, c.pendingLeftMs);
  }
  b[7] = static_cast<uint8_t>(k);
  return kTimingHead + kTimingEntry * k;
}

bool decodeTiming(const uint8_t *b, size_t n, Timing &t) {
  if (n < kTimingHead || b[0] != 1 || b[7] > kMaxLists || n < kTimingHead + kTimingEntry * static_cast<size_t>(b[7])) return false;
  t.scene = get16(b + 1);
  t.sceneLeftMs = get32(b + 3);
  for (size_t i = 0; i < b[7]; i++) {
    const uint8_t *e = b + kTimingHead + kTimingEntry * i;
    CueTiming c;
    c.list = e[0];
    c.follow = e[1] & 1;
    c.cue = static_cast<int16_t>(get16(e + 2));
    c.pending = (e[1] & 2) ? static_cast<int16_t>(get16(e + 4)) : -1;
    c.fadeLeftMs = get32(e + 6);
    c.followLeftMs = get32(e + 10);
    c.pendingLeftMs = get32(e + 14);
    t.lists.push_back(c);
  }
  return true;
}

uint16_t Core::sendControl(const std::string &cmd) {
  if (!active_ || isLeader() || cmd.size() > kMaxControl) return 0;
  if (pending_.size() >= 16) {
    const uint16_t gone = pending_.front().seq;
    pending_.erase(pending_.begin()), ctlLost_++;
    controlDone(gone, 0);
  }
  PendingControl p;
  if (!++ctlSeq_) ++ctlSeq_;  // (0 means none)
  p.seq = ctlSeq_;
  p.cmd = cmd;
  pending_.push_back(p);
  // Only the oldest is on the air: this one goes now if nothing is waiting before it
  if (!pending_.front().tries) sendControlFrame(pending_.front());
  return p.seq;
}

void Core::sendControlFrame(PendingControl &p) {
  p.tries++;
  p.atMs = clock_.millis();
  uint8_t b[kMaxBody];
  put48(b, leader());  // whoever leads now (it may have changed since the first try)
  put16(b + 6, p.seq);
  memcpy(b + kControlHead, p.cmd.data(), p.cmd.size());
  // (p is not touched after this: where the answer arrives inside the send, as in the tests, it's gone)
  sendFrame(Type::Control, b, kControlHead + p.cmd.size());
}

void Core::controlDone(uint16_t seq, int code) {
  if (results_.size() >= 16) results_.erase(results_.begin());
  results_.push_back(ControlResult{seq, static_cast<int16_t>(code)});
  if (onControlResult) onControlResult(seq, code);
}

void Core::handleControl(uint64_t from, const uint8_t *b, size_t n) {
  if (n < kControlHead || get48(b) != self_.id || !member(from) || !isLeader() || !onControl) return;
  const uint16_t seq = get16(b + 6);
  const uint32_t session = peerSession(from);
  int16_t code = 0;
  for (const DoneControl &d : done_)
    if (d.from == from && d.session == session && d.seq == seq && d.code) code = d.code;  // done already: the answer was lost
  if (!code) {
    code = static_cast<int16_t>(onControl(from, std::string(reinterpret_cast<const char *>(b + kControlHead), n - kControlHead)));
    if (!code) code = 200;
    done_[doneNext_] = DoneControl{from, session, seq, code};
    doneNext_ = (doneNext_ + 1) % (sizeof(done_) / sizeof(done_[0]));
  }
  uint8_t a[10];
  put48(a, from);
  put16(a + 6, seq);
  put16(a + 8, static_cast<uint16_t>(code));
  sendFrame(Type::Ack, a, sizeof(a));
}

bool Core::sendPair(uint64_t to, const PairMsg &m) {
  if (!active_ || !member(to)) return false;
  uint8_t b[kMaxBody];
  put48(b, to);
  b[6] = (m.on ? 1 : 0) | (m.ask ? 2 : 0);
  put16(b + 7, m.secondsLeft);
  b[9] = m.heard;
  b[10] = m.paired;
  const size_t wn = std::min(m.why.size(), kMaxBody - kPairHead);
  memcpy(b + kPairHead, m.why.data(), wn);
  return sendFrame(Type::Pair, b, kPairHead + wn);
}

bool Core::sendInput(const InputMsg &m) {
  if (!active_) return false;
  const size_t nl = m.nameLen();
  if (kInputHead + nl + m.n > kMaxBody) return false;
  uint8_t b[kMaxBody];
  b[0] = m.tag, b[1] = m.kind, b[2] = m.priority;
  put16(b + 3, m.offset);
  put16(b + 5, m.total);
  b[7] = static_cast<uint8_t>(nl);
  memcpy(b + kInputHead, m.name, nl);
  if (m.n) memcpy(b + kInputHead + nl, m.slots, m.n);
  return sendFrame(Type::Input, b, kInputHead + nl + m.n);
}

void Core::onFrame(const uint8_t src[6], const uint8_t *f, size_t n, int rssi) {
  if (!active_ || n < kHeader + kTag || f[0] != kMagic0 || f[1] != kMagic1) return;
  if (f[2] != format_) return handleOtherFormat(macId(src), f, n);
  const uint64_t from = macId(src);
  if (from == self_.id) return;
  const uint32_t c = get32(f + 4);
  uint8_t nonce[13], body[kMaxBody];
  makeNonce(nonce, from, c, f[3]);
  const size_t bn = n - kHeader - kTag;
  if (!crypto_.open(nonce, f + kHeader, n - kHeader, body)) {
    rejected_++;  // another cluster, or damaged
    return;
  }
  const Type type = static_cast<Type>(f[3]);
  // Replays: each sender's counter only goes up
  auto it = std::find_if(seen_.begin(), seen_.end(), [&](const Seen &s) { return s.id == from; });
  if (it != seen_.end()) {
    if (c <= it->counter) {
      // A replay, or a node whose stored counter was wiped (its flash erased, adopted again): it
      // counts from the bottom, and was refused until this node restarted too. Our Sessions say
      // where it's to go on from (a replay only makes us say what the sender knows already).
      if (type == Type::Session || type == Type::Hello) {
        const uint32_t now = clock_.millis(), last = it->counter;
        auto s = std::find_if(stale_.begin(), stale_.end(), [&](const Stale &x) { return x.id == from; });
        if (s == stale_.end()) {
          if (stale_.size() >= kMaxStale) stale_.erase(stale_.begin());
          stale_.push_back({from, last, now});
        } else {
          s->counter = last, s->atMs = now;
        }
      }
      rejected_++;
      return;
    }
    it->counter = c;
  } else {
    // Not heard since this node's link came up: its counter proves nothing yet (a recording would
    // pass). It's taken once it echoes our session (A-46), or at once if its Hello says it's from
    // firmware that sends no Sessions.
    bool ok = legacy_;
    if (!ok && type == Type::Session) ok = handleSession(from, c, body, bn);
    if (!ok && type == Type::Hello && bn >= kHelloHead && bn >= kHelloHead + body[29]) {
      const size_t at = leadAt(body, bn);
      ok = !at || !(body[at + 1] & kLeadSessions);
    }
    if (!ok) {
      if (type != Type::Session) rejected_++;  // (a Session that doesn't echo us yet is normal)
      return;
    }
    // (handleSession may have answered, and the answer brought this sender in already)
    it = std::find_if(seen_.begin(), seen_.end(), [&](const Seen &s) { return s.id == from; });
    if (it == seen_.end()) {
      if (seen_.size() >= 4 * kMaxMembers) seen_.erase(seen_.begin());
      seen_.push_back({from, c});
    } else if (c > it->counter) {
      it->counter = c;
    }
    if (type == Type::Session) {
      in_++;
      return;  // already read
    }
  }
  in_++;
  switch (type) {
    case Type::Session: handleSession(from, c, body, bn); break;
    case Type::Hello: handleHello(from, body, bn, rssi); break;
    case Type::Chunk: handleChunk(body, bn); break;
    case Type::Request: handleRequest(from, body, bn); break;
    case Type::Output:
      // only the leader's, and from a member we know (so a node can't lead before it's heard)
      if (bn >= kOutputHead && member(from) && onOutput) {
        const size_t cnt = std::min<size_t>(body[1], (bn - kOutputHead) / kOutputEntry);
        LightValue v[kMaxOutputEntries];
        for (size_t i = 0; i < cnt; i++) {
          const uint8_t *e = body + kOutputHead + i * kOutputEntry;
          v[i].lightId = e[0];
          v[i].v.dim = e[1], v[i].v.r = e[2], v[i].v.g = e[3], v[i].v.b = e[4], v[i].v.w = e[5];
          v[i].v.ct = e[6], v[i].v.gm = e[7];
        }
        // After the entries: the effects, then the fire counts, each if flagged and all there
        const uint8_t *x = body + kOutputHead + cnt * kOutputEntry;
        size_t left = bn - (kOutputHead + cnt * kOutputEntry);
        if (body[0] & kOutputHasFx) {
          if (left >= cnt)
            for (size_t i = 0; i < cnt; i++) v[i].v.fx = x[i];
          x += cnt, left = left >= cnt ? left - cnt : 0;
        }
        if ((body[0] & kOutputHasFire) && left >= cnt)
          for (size_t i = 0; i < cnt; i++) v[i].fire = x[i];
        onOutput(from == leader(), body[0] & 1, v, cnt);
      }
      break;
    case Type::State:
      if (bn >= kStateLen && member(from) && onState) {
        ShowState s;
        for (size_t i = 0; i < kMaxLists; i++) s.cues[i] = static_cast<int16_t>(get16(body + 2 * i));
        const uint8_t *p = body + 2 * kMaxLists;
        s.master = p[0];
        s.blackout = p[1] & 1;
        s.programmer = p[2];
        s.editing = get16(p + 3);
        if (bn > kStateLen) decodeStateMore(body + kStateLen, bn - kStateLen, s);
        onState(from == leader(), s);
      }
      break;
    case Type::Timing:
      if (member(from) && onTiming) {
        Timing t;
        if (decodeTiming(body, bn, t)) onTiming(from == leader(), t);
      }
      break;
    case Type::Battery: handleBattery(from, body, bn); break;
    case Type::Fw:
      if (bn && member(from) && onFw) onFw(from, body, bn);
      break;
    case Type::Control: handleControl(from, body, bn); break;
    case Type::Pair:
      if (bn >= kPairHead && get48(body) == self_.id && member(from) && onPair) {
        PairMsg m;
        m.from = from;
        m.on = body[6] & 1;
        m.ask = body[6] & 2;
        m.secondsLeft = get16(body + 7);
        m.heard = body[9];
        m.paired = body[10];
        m.why.assign(reinterpret_cast<const char *>(body + kPairHead), bn - kPairHead);
        onPair(m);
      }
      break;
    case Type::Ack:
      if (bn >= 10 && get48(body) == self_.id) {
        const uint16_t seq = get16(body + 6);
        auto it = std::find_if(pending_.begin(), pending_.end(), [&](const PendingControl &p) { return p.seq == seq; });
        if (it != pending_.end()) {
          pending_.erase(it);
          controlDone(seq, get16(body + 8));  // (after: what it calls may send another)
          if (!pending_.empty() && !pending_.front().tries) sendControlFrame(pending_.front());  // the next one in line
        }
      }
      break;
    case Type::Input:
      if (bn >= kInputHead && bn >= kInputHead + body[7] && body[7] <= kInputName && member(from) && isLeader() && onInput) {
        InputMsg m;
        m.from = from;
        m.tag = body[0], m.kind = body[1], m.priority = body[2];
        m.offset = get16(body + 3);
        m.total = get16(body + 5);
        memcpy(m.name, body + kInputHead, body[7]);  // (body[7] <= kInputName: checked above)
        m.name[body[7]] = '\0';
        m.slots = body + kInputHead + body[7];
        m.n = bn - kInputHead - body[7];
        if (m.total <= 512 && m.offset + m.n <= m.total) onInput(m);
      }
      break;
  }
}

void Core::handleHello(uint64_t from, const uint8_t *b, size_t n, int rssi) {
  if (n < kHelloHead || get48(b) != from || n < kHelloHead + b[29]) return;
  Member *m = member(from);
  if (!m) {
    if (members_.size() >= kMaxMembers) return;
    members_.push_back(Member());
    m = &members_.back();
    m->id = from;
  }
  m->priority = b[6];
  m->sidusAddr = get16(b + 7);
  m->version = getVersion(b + 9);
  m->uptimeS = get32(b + 19);
  m->bootMs = clock_.millis() - m->uptimeS * 1000;
  m->ip = get32(b + 23);
  m->oscPort = get16(b + 27);
  m->name.assign(reinterpret_cast<const char *>(b + kHelloHead), b[29]);
  if (n >= kHelloHead + b[29] + kHealthBytes) {
    const uint8_t *h = b + kHelloHead + b[29];
    m->health.known = true;
    const uint8_t link = h[0] & 0x7F;  // the top bit: updating (0.18.3)
    m->health.link = link <= 3 ? static_cast<Link>(link) : Link::None;
    m->health.updating = (h[0] & 0x80) != 0;
    m->health.wifiRssi = static_cast<int8_t>(h[1]);
    m->health.heapKB = get16(h + 2);
    m->health.resetReason = h[4];
    m->health.crashes = get16(h + 5);
    // (its Battery frame has them all, with their ages: the Hello's eight are for older nodes)
    const bool fromFrame = m->batteriesAtMs && clock_.millis() - m->batteriesAtMs < 3 * kHelloMs;
    if (!fromFrame) m->health.batteries.clear(), m->batteriesAtMs = 0;
    const size_t at = kHelloHead + b[29] + kHealthBytes;
    if (!fromFrame && n > at && b[at] <= kMaxBatteries && n >= at + 1 + 4u * b[at])
      for (size_t i = 0; i < b[at]; i++) {
        const uint8_t *e = b + at + 1 + 4 * i;
        LightBattery l;
        l.light = e[0], l.pct = e[1] & 0x7F, l.cable = (e[1] & 0x80) != 0, l.minutes = get16(e + 2);
        m->health.batteries.push_back(l);
      }
  }
  {
    // Who leads: the last 6 bytes, after the health and the battery lights
    const size_t at = leadAt(b, n);
    m->ext = at != 0;
    m->lead = m->ext && (b[at + 1] & 1);
    m->alone = m->ext && (b[at + 1] & 2);
    m->settling = m->ext && (b[at + 1] & kLeadSettling);
    m->term = m->ext ? get32(b + at + 2) : 0;
    topTerm_ = std::max(topTerm_, m->term);
  }
  m->rssi = rssi;
  m->lastSeenMs = clock_.millis();
  // They have newer shared data: ask for it (unless it's already on its way)
  const uint32_t now = clock_.millis();
  const bool coming = rxVersion_ == m->version && rxCount_ && rxHave_ < rxCount_ && now - lastRequestMs_ < 3000;
  if (version_ < m->version && !coming && !(received_ && receivedVersion_ == m->version) && !refused(m->version) &&
      (now - lastRequestMs_ >= 2000 || !lastRequestMs_)) {
    lastRequestMs_ = now ? now : 1;
    uint8_t r[10];
    putVersion(r, m->version);
    sendFrame(Type::Request, r, sizeof(r));
  }
}

void Core::handleRequest(uint64_t from, const uint8_t *b, size_t n) {
  (void)from;
  if (n < 10 || blobDropped_ || (blob_.empty() && version_.counter == 0)) return;
  const Version want = getVersion(b);
  if (want != version_) return;
  // The node that made it answers; if it's gone, the leader does. If the leader hasn't got it
  // either (it was switched off when the change was made, and the node that made it isn't here
  // now), the member with the lowest ID that has it does: nobody used to, and since a node that
  // is behind publishes nothing, the rig then ran the leader's old show and shared no change.
  const bool originHere = version_.origin == self_.id;
  const bool originGone = !originHere && !member(version_.origin);
  bool serve = originHere || (originGone && isLeader());
  if (!serve && originGone) {
    const Member *lead = member(leader());
    if (lead && lead->version != want) {
      serve = true;
      for (const Member &m : members_)
        if (m.version == want && m.id < self_.id) serve = false;
    }
  }
  if (!serve) return;
  const uint32_t now = clock_.millis();
  if (passesLeft_ && now - lastServeMs_ < 1500) return;  // already sending it
  lastServeMs_ = now;
  if (!passesLeft_) sendIndex_ = 0;
  passesLeft_ = std::max<uint8_t>(passesLeft_, 1);
}

void Core::handleChunk(const uint8_t *b, size_t n) {
  if (n < kChunkHead) return;
  const Version v = getVersion(b);
  const uint32_t total = get32(b + 10);
  const uint16_t index = get16(b + 14), count = get16(b + 16);
  if (!(version_ < v) || count != chunkCount(total) || index >= count) return;
  if (received_ && receivedVersion_ == v) return;
  if (refused(v)) return;
  // No memory to hold it, let alone apply it, or bigger than any version may be: left alone for a
  // while, and the app is told. (One over kMaxBlob used to be dropped a piece at a time without a
  // word: the node asked for it again every 2 s, the sender sent all of it each time, and the link
  // never went quiet, T-12.)
  if (total > room_ || total > kMaxBlob) {
    refuse(v);
    tooBig_ = v, tooBigBytes_ = total, hasTooBig_ = true;
    return;
  }
  // The same version in the same number of pieces but another length: not the text being
  // collected (two nodes sending different text under one number). Its last piece would be
  // written past the end of what was made room for.
  if (rxVersion_ == v && rxCount_ == count && rx_.size() != total) return;
  if (rxVersion_ != v || rxCount_ != count) {
    if (rxVersion_ != v && rxCount_ && v < rxVersion_) return;  // an older one than we're collecting
    rxVersion_ = v;
    rx_.assign(total, '\0');
    rxGot_.assign(count, false);
    rxCount_ = count;
    rxHave_ = 0;
  }
  const size_t off = static_cast<size_t>(index) * kChunkData;
  const size_t len = std::min<size_t>(kChunkData, total - off);
  if (n != kChunkHead + len || rxGot_[index]) return;
  memcpy(&rx_[off], b + kChunkHead, len);
  rxGot_[index] = true;
  rxLastMs_ = clock_.millis();
  if (++rxHave_ < rxCount_) return;
  received_ = true;
  receivedVersion_ = v;
  // Handed over, not copied, and the collecting state let go (it used to keep a second copy of
  // every version for good)
  receivedBlob_.swap(rx_);
  std::string().swap(rx_);
  std::vector<bool>().swap(rxGot_);
  rxCount_ = rxHave_ = 0;
  rxVersion_ = Version();
}

void Core::tick() {
  if (!active_) return;
  const uint32_t now = clock_.millis();
  members_.erase(std::remove_if(members_.begin(), members_.end(),
                                [&](const Member &m) { return now - m.lastSeenMs > kMemberTimeoutMs; }),
                 members_.end());
  elect(now);
  if (rxCount_ && now - rxLastMs_ >= kCollectMs) {
    bool held = false;
    for (const Member &m : members_) held = held || m.version == rxVersion_;
    if (!held) {
      std::string().swap(rx_);
      std::vector<bool>().swap(rxGot_);
      rxCount_ = rxHave_ = 0;
      rxVersion_ = Version();
    }
  }
  if (!lastHelloMs_ || now - lastHelloMs_ >= kHelloMs) {
    lastHelloMs_ = now ? now : 1;
    sendHello();
  }
  others_.erase(std::remove_if(others_.begin(), others_.end(), [&](const OtherFormat &o) { return now - o.heardMs > 600000u; }),
                others_.end());
  // Commands for the leader it hasn't answered yet: the oldest, tried again until it's answered or
  // given up, then the next
  if (!pending_.empty() && isLeader()) {  // this node leads now: they were for the one before
    std::vector<PendingControl> gone;
    gone.swap(pending_);
    for (const PendingControl &p : gone) ctlLost_++, controlDone(p.seq, 0);
  } else if (!pending_.empty() && now - pending_.front().atMs >= kControlRetryMs) {
    if (pending_.front().tries >= kControlTries) {
      const uint16_t gone = pending_.front().seq;
      pending_.erase(pending_.begin());
      ctlLost_++;
      controlDone(gone, 0);
      if (!pending_.empty() && !pending_.front().tries) sendControlFrame(pending_.front());
    } else {
      sendControlFrame(pending_.front());
    }
  }
  // The shared data goes out a chunk at a time, paced so the link stays light
  if (passesLeft_ && !blobDropped_ && now - lastChunkMs_ >= 8) {
    lastChunkMs_ = now;
    const size_t count = chunkCount(blob_.size());
    const size_t off = sendIndex_ * kChunkData;
    const size_t len = std::min<size_t>(kChunkData, blob_.size() - std::min(off, blob_.size()));
    uint8_t c[kMaxBody];
    putVersion(c, version_);
    put32(c + 10, static_cast<uint32_t>(blob_.size()));
    put16(c + 14, static_cast<uint16_t>(sendIndex_));
    put16(c + 16, static_cast<uint16_t>(count));
    c[18] = c[19] = 0;
    if (len) memcpy(c + kChunkHead, blob_.data() + off, len);
    sendFrame(Type::Chunk, c, kChunkHead + len);
    if (++sendIndex_ >= count) {
      sendIndex_ = 0;
      passesLeft_--;
    }
  }
}

namespace {
// Of two nodes that both say they lead, a is the one to follow: the lowest priority number; then
// one that leads with members over one that leads alone (a node that was cut off); then the one
// that has led longest (the lower term). The newer claim used to win: a member that dropped out
// twice came back with a higher term and took the lead, and the show, from the running leader.
bool outranks(uint8_t pa, bool aloneA, uint32_t ta, uint64_t ia, uint8_t pb, bool aloneB, uint32_t tb, uint64_t ib) {
  if (pa != pb) return pa < pb;
  if (aloneA != aloneB) return !aloneA;
  if (ta != tb) return ta < tb;
  return ia < ib;
}
// When nobody leads, a goes before b: the lowest priority number; then a node that has been
// running over one that has just started (kFreshS); then the lowest ID
bool ahead(uint8_t pa, uint32_t upA, uint64_t ia, uint8_t pb, uint32_t upB, uint64_t ib) {
  if (pa != pb) return pa < pb;
  const bool fa = upA < kFreshS, fb = upB < kFreshS;
  if (fa != fb) return !fa;
  return ia < ib;
}
}  // namespace

bool Core::anyLegacy() const {
  if (legacy_) return true;
  for (const Member &m : members_)
    if (!m.ext) return true;
  return false;
}

// The rule before 0.19.16: lowest priority, then up longest, then lowest ID
uint64_t Core::legacyLeader() const {
  // Our own start is 0 on our clock
  const Member *best = nullptr;
  auto boot = [](const Member *m) { return m ? m->bootMs : 0u; };
  auto id = [&](const Member *m) { return m ? m->id : self_.id; };
  auto prio = [&](const Member *m) { return m ? m->priority : self_.priority; };
  auto better = [&](const Member *a, const Member *b) {  // a leads rather than b
    if (prio(a) != prio(b)) return prio(a) < prio(b);
    const int32_t d = static_cast<int32_t>(boot(a) - boot(b));
    if (d <= -static_cast<int32_t>(kSameBootMs)) return true;  // a started well before b
    if (d >= static_cast<int32_t>(kSameBootMs)) return false;
    return id(a) < id(b);
  };
  for (const Member &m : members_)
    if (better(&m, best)) best = &m;
  return id(best);
}

uint64_t Core::leader() const {
  if (anyLegacy()) return legacyLeader();
  // Whoever says it leads and nobody outranks
  bool have = leading_, ba = alone_;
  uint8_t bp = self_.priority;
  uint32_t bt = term_;
  uint64_t bi = self_.id;
  for (const Member &m : members_)
    if (m.lead && (!have || outranks(m.priority, m.alone, m.term, m.id, bp, ba, bt, bi)))
      have = true, bp = m.priority, ba = m.alone, bt = m.term, bi = m.id;
  if (have) return bi;
  // Nobody yet (a cluster that has just started, or whose leader has just gone): who's first in line
  uint32_t bu = clock_.millis() / 1000;
  for (const Member &m : members_)
    if (ahead(m.priority, m.uptimeS, m.id, bp, bu, bi)) bp = m.priority, bu = m.uptimeS, bi = m.id;
  return bi;
}

bool Core::isLeader() const {
  if (yielding()) return false;
  if (anyLegacy()) return legacyLeader() == self_.id;
  return leading_ && leader() == self_.id;
}

// Takes or gives up the lead. Called every tick, before the Hello that says so.
void Core::elect(uint32_t now) {
  if (yielding()) {  // a member on an older format is heard: it leads, or another of its kind does
    if (leading_) leading_ = false, alone_ = false, lastHelloMs_ = 0;
    return;
  }
  if (anyLegacy()) {
    // The old rule decides, and we say what it says: when the last old node is updated, whoever
    // led by it carries straight on
    const bool lead = legacyLeader() == self_.id;
    if (lead && !leading_) {
      for (const Member &m : members_) term_ = std::max(term_, m.term);
      term_++;
    }
    leading_ = lead;
    return;
  }
  uint32_t top = std::max(term_, topTerm_);
  const Member *c = nullptr;  // the member to follow, of those that say they lead
  for (const Member &m : members_) {
    top = std::max(top, m.term);
    if (m.lead && (!c || outranks(m.priority, m.alone, m.term, m.id, c->priority, c->alone, c->term, c->id))) c = &m;
  }
  if (leading_) {
    if (c && outranks(c->priority, c->alone, c->term, c->id, self_.priority, alone_, term_, self_.id)) {
      leading_ = false;  // two led (they couldn't hear each other for a while, say): this one follows
      alone_ = false;
      lastHelloMs_ = 0;
      return;
    }
    if (members_.empty()) {
      alone_ = true;  // nobody hears us, as far as we can tell
      notAloneSinceMs_ = 0;
    } else if (alone_) {
      // Heard again. Once no other node says it leads (it has followed us), this lead is an ordinary one
      if (c) notAloneSinceMs_ = 0;
      else if (!notAloneSinceMs_) notAloneSinceMs_ = now ? now : 1;
      else if (now - notAloneSinceMs_ >= claimAfterMs_) alone_ = false, lastHelloMs_ = 0;
    }
    return;
  }
  alone_ = false;
  bool take = false;
  if (c) {
    take = self_.priority < c->priority;  // the lowest priority number always leads
  } else if (now - activeSinceMs_ >= claimAfterMs_) {
    take = true;  // nobody leads: the first in line does
    for (const Member &m : members_)
      if (ahead(m.priority, m.uptimeS, m.id, self_.priority, now / 1000, self_.id)) take = false;
  }
  if (take) {
    term_ = top + 1;
    leading_ = true;
    alone_ = members_.empty();
    notAloneSinceMs_ = 0;
    lastHelloMs_ = 0;  // say so now
  }
}

bool Core::synced() const {
  for (const Member &m : members_)
    if (m.version != version_) return false;
  return true;
}

bool Core::sidusClash() const {
  for (const Member &m : members_)
    if (m.sidusAddr == self_.sidusAddr && m.id < self_.id) return true;
  return false;
}

}  // namespace cluster
}  // namespace aether
