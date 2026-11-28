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

uint32_t hash(const std::string &s) {
  uint32_t h = 2166136261u;
  for (unsigned char c : s) {
    h ^= c;
    h *= 16777619u;
  }
  return h;
}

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
  rxCount_ = rxHave_ = 0;
  rxVersion_ = Version();
  passesLeft_ = 0;
  lastHelloMs_ = 0;
}

void Core::setShared(const Version &v, const std::string &blob) {
  version_ = v;
  blob_ = blob;
}

void Core::localChange(const std::string &blob) {
  uint32_t top = version_.counter;
  for (const Member &m : members_) top = std::max(top, m.version.counter);
  version_.counter = top + 1;
  version_.origin = self_.id;
  blob_ = blob;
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
  f[2] = kFormat;
  f[3] = static_cast<uint8_t>(t);
  const uint32_t c = counter_++;
  put32(f + 4, c);
  uint8_t nonce[13];
  makeNonce(nonce, self_.id, c, f[3]);
  if (!crypto_.seal(nonce, body, n, f + kHeader)) return false;
  out_++;
  return radio_.send(f, kHeader + n + kTag);
}

void Core::sendHello() {
  uint8_t b[64];
  put48(b, self_.id);
  b[6] = self_.priority;
  put16(b + 7, self_.sidusAddr);
  putVersion(b + 9, version_);
  put32(b + 19, clock_.millis() / 1000);
  const size_t nl = std::min<size_t>(self_.name.size(), 32);
  b[23] = static_cast<uint8_t>(nl);
  memcpy(b + 24, self_.name.data(), nl);
  sendFrame(Type::Hello, b, 24 + nl);
}

Member *Core::member(uint64_t id) {
  for (Member &m : members_)
    if (m.id == id) return &m;
  return nullptr;
}

void Core::onFrame(const uint8_t src[6], const uint8_t *f, size_t n, int rssi) {
  if (!active_ || n < kHeader + kTag || f[0] != kMagic0 || f[1] != kMagic1 || f[2] != kFormat) return;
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
  // Replays: each sender's counter only goes up
  auto it = std::find_if(seen_.begin(), seen_.end(), [&](const Seen &s) { return s.id == from; });
  if (it != seen_.end()) {
    if (c <= it->counter) {
      rejected_++;
      return;
    }
    it->counter = c;
  } else {
    if (seen_.size() >= 4 * kMaxMembers) seen_.erase(seen_.begin());
    seen_.push_back({from, c});
  }
  in_++;
  switch (static_cast<Type>(f[3])) {
    case Type::Hello: handleHello(from, body, bn, rssi); break;
    case Type::Chunk: handleChunk(body, bn); break;
    case Type::Request: handleRequest(from, body, bn); break;
  }
}

void Core::handleHello(uint64_t from, const uint8_t *b, size_t n, int rssi) {
  if (n < 24 || get48(b) != from || n < 24u + b[23]) return;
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
  m->name.assign(reinterpret_cast<const char *>(b + 24), b[23]);
  m->rssi = rssi;
  m->lastSeenMs = clock_.millis();
  // They have newer shared data: ask for it (unless it's already on its way)
  const uint32_t now = clock_.millis();
  const bool coming = rxVersion_ == m->version && rxCount_ && rxHave_ < rxCount_ && now - lastRequestMs_ < 3000;
  if (version_ < m->version && !coming && !(received_ && receivedVersion_ == m->version) &&
      (now - lastRequestMs_ >= 2000 || !lastRequestMs_)) {
    lastRequestMs_ = now ? now : 1;
    uint8_t r[10];
    putVersion(r, m->version);
    sendFrame(Type::Request, r, sizeof(r));
  }
}

void Core::handleRequest(uint64_t from, const uint8_t *b, size_t n) {
  (void)from;
  if (n < 10 || (blob_.empty() && version_.counter == 0)) return;
  const Version want = getVersion(b);
  if (want != version_) return;
  // The node that made it answers; if it's gone, the leader does
  const bool originHere = version_.origin == self_.id;
  const bool originGone = !originHere && !member(version_.origin);
  if (!originHere && !(originGone && isLeader())) return;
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
  if (!(version_ < v) || total > kMaxBlob || count != chunkCount(total) || index >= count) return;
  if (received_ && receivedVersion_ == v) return;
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
  if (++rxHave_ < rxCount_) return;
  received_ = true;
  receivedVersion_ = v;
  receivedBlob_ = rx_;
}

void Core::tick() {
  if (!active_) return;
  const uint32_t now = clock_.millis();
  members_.erase(std::remove_if(members_.begin(), members_.end(),
                                [&](const Member &m) { return now - m.lastSeenMs > kMemberTimeoutMs; }),
                 members_.end());
  if (!lastHelloMs_ || now - lastHelloMs_ >= kHelloMs) {
    lastHelloMs_ = now ? now : 1;
    sendHello();
  }
  // The shared data goes out a chunk at a time, paced so the link stays light
  if (passesLeft_ && now - lastChunkMs_ >= 8) {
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

uint64_t Core::leader() const {
  uint64_t best = self_.id;
  uint8_t bp = self_.priority;
  for (const Member &m : members_)
    if (m.priority < bp || (m.priority == bp && m.id < best)) best = m.id, bp = m.priority;
  return best;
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
