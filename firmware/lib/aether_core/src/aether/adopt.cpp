#include "adopt.h"

#include "access.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace aether {
namespace adopt {

namespace {

void put48(uint8_t *p, uint64_t v) {
  for (int i = 0; i < 6; i++) p[i] = static_cast<uint8_t>(v >> (40 - 8 * i));
}
uint64_t get48(const uint8_t *p) {
  uint64_t v = 0;
  for (int i = 0; i < 6; i++) v = v << 8 | p[i];
  return v;
}
void head(uint8_t *b, Type t) {
  b[0] = kMagic0, b[1] = kMagic1, b[2] = kFormat, b[3] = static_cast<uint8_t>(t);
}
// A string with its length in front (at most max bytes)
size_t putStr(uint8_t *p, const std::string &s, size_t max) {
  const size_t n = std::min(s.size(), max);
  p[0] = static_cast<uint8_t>(n);
  memcpy(p + 1, s.data(), n);
  return 1 + n;
}
bool getStr(const uint8_t *&p, const uint8_t *end, std::string &s, size_t max) {
  if (p >= end) return false;
  const size_t n = *p++;
  if (n > max || static_cast<size_t>(end - p) < n) return false;
  s.assign(reinterpret_cast<const char *>(p), n);
  p += n;
  return true;
}
// The new node's reply: one byte, sealed
constexpr size_t kAdoptedBody = 6 + 6 + kNonce + 1 + kTag;

}  // namespace

bool packCreds(const Creds &c, uint8_t *out, size_t cap, size_t &n) {
  if (c.ssid.size() > 32 || c.pass.size() > 63 || c.cluster.size() > 32) return false;
  const size_t need = 3 + c.ssid.size() + c.pass.size() + c.cluster.size() + 16 + 1;
  if (need > cap) return false;
  uint8_t *p = out;
  p += putStr(p, c.ssid, 32);
  p += putStr(p, c.pass, 63);
  p += putStr(p, c.cluster, 32);
  memcpy(p, c.key, 16);
  p += 16;
  *p++ = c.channel;
  n = static_cast<size_t>(p - out);
  return true;
}

bool unpackCreds(const uint8_t *p, size_t n, Creds &c) {
  const uint8_t *end = p + n;
  if (!getStr(p, end, c.ssid, 32) || !getStr(p, end, c.pass, 63) || !getStr(p, end, c.cluster, 32)) return false;
  if (end - p != 17) return false;
  memcpy(c.key, p, 16);
  c.channel = p[16];
  return c.channel <= kMaxChannel;
}

std::string checkCode(Crypto &c, const uint8_t pub[kPub]) {
  uint8_t h[32];
  c.sha256(pub, kPub, h);
  const uint32_t v = (static_cast<uint32_t>(h[0]) << 16 | static_cast<uint32_t>(h[1]) << 8 | h[2]) % 1000000u;
  char b[8];
  snprintf(b, sizeof(b), "%06u", static_cast<unsigned>(v));
  return b;
}

void sessionKey(Crypto &c, const uint8_t shared[32], const uint8_t newPub[kPub], const uint8_t adopterPub[kPub],
                uint8_t key[16]) {
  uint8_t in[32 + 2 * kPub + 12];
  memcpy(in, shared, 32);
  memcpy(in + 32, newPub, kPub);
  memcpy(in + 32 + kPub, adopterPub, kPub);
  memcpy(in + 32 + 2 * kPub, "aether adopt", 12);
  uint8_t h[32];
  c.sha256(in, sizeof(in), h);
  memcpy(key, h, 16);
}

// ---- NewNode -----------------------------------------------------------------------------------

bool NewNode::begin(uint64_t id, const std::string &name, const std::string &board, const std::string &fw) {
  id_ = id, name_ = name, board_ = board, fw_ = fw;
  ready_ = crypto_.keyPair(priv_, pub_);
  if (ready_) code_ = checkCode(crypto_, pub_);
  return ready_;
}

void NewNode::setOn(bool on) {
  if (on && !on_) {
    lastBeaconMs_ = lastHopMs_ = 0;
    anchored_ = false;
  }
  on_ = (on || adopted_) && ready_;
}

uint8_t NewNode::nextChannel() {
  if (!home_) return static_cast<uint8_t>(channel_ % kMaxChannel + 1);
  if (++beat_ % 4) return home_;
  do away_ = static_cast<uint8_t>(away_ % kMaxChannel + 1);
  while (away_ == home_);
  return away_;
}

void NewNode::sendBeacon() {
  uint8_t b[kMaxFrame];
  head(b, Type::Beacon);
  uint8_t *p = b + kHead;
  put48(p, id_);
  p += 6;
  memcpy(p, pub_, kPub);
  p += kPub;
  p += putStr(p, name_, 32);
  p += putStr(p, board_, 24);
  p += putStr(p, fw_, 24);
  radio_.send(b, static_cast<size_t>(p - b));
}

void NewNode::tick() {
  if (!on_ || adopted_) return;  // adopted: it restarts onto the network (it still answers an Adopt again)
  const uint32_t now = clock_.millis();
  if (anchored_ && now - lastHereMs_ >= kAnchorMs) anchored_ = false;  // they've gone quiet: look again
  if (!anchored_ && hopAllowed_ && (now - lastHopMs_ >= kDwellMs || !lastHopMs_)) {
    lastHopMs_ = now ? now : 1;
    const uint8_t ch = nextChannel();
    if (ch != channel_) {
      channel_ = ch;
      if (setChannel) setChannel(channel_);
      lastBeaconMs_ = 0;  // say it on each channel at once
    }
  }
  if (now - lastBeaconMs_ >= kBeaconMs || !lastBeaconMs_) {
    lastBeaconMs_ = now ? now : 1;
    sendBeacon();
  }
}

void NewNode::onFrame(const uint8_t *f, size_t n, int rssi) {
  (void)rssi;
  if (!on_ || n < kHead || f[0] != kMagic0 || f[1] != kMagic1 || f[2] != kFormat) return;
  const uint8_t *b = f + kHead;
  const size_t bn = n - kHead;
  switch (static_cast<Type>(f[3])) {
    case Type::Here: {
      if (bn < 8) return;
      const uint8_t ch = b[6];
      const uint8_t *p = b + 8;
      std::string nm;
      if (!getStr(p, b + bn, nm, 32)) return;
      heardName_ = access::hostText(nm);  // (unsigned: only what a node name can hold)
      lastHereMs_ = clock_.millis();
      if (ch >= 1 && ch <= kMaxChannel && ch != channel_) {
        // It names another channel than the one it came on (heard from the channel next door, or
        // made up: a Here isn't signed, and one moving the radio dragged the setup access point,
        // and the phone on it, away). Not while anyone is on the access point, and only once a
        // second Here names the same channel (A-48).
        const uint32_t now = clock_.millis();
        const bool again = ch == pendingCh_ && now - pendingAtMs_ < kAnchorMs;
        pendingCh_ = ch, pendingAtMs_ = now;
        if (!hopAllowed_ || !again) break;
        pendingCh_ = 0;
        channel_ = ch;
        if (setChannel) setChannel(ch);
      }
      anchored_ = true;
      break;
    }
    case Type::Adopt:
      handleAdopt(b, bn);
      break;
    default:
      break;
  }
}

void NewNode::handleAdopt(const uint8_t *b, size_t n) {
  if (n < 12 + kPub + kNonce + kTag || get48(b) != id_) return;
  const uint64_t from = get48(b + 6);
  const uint8_t *apub = b + 12, *nonce = apub + kPub, *sealed = nonce + kNonce;
  const size_t sn = n - 12 - kPub - kNonce;
  // The same Adopt again (our answer was lost): answer again, don't apply it twice
  const bool again = adopted_ && from == adoptedBy_ && !memcmp(nonce, adoptedNonce_, kNonce);
  if (adopted_ && !again) return;
  if (!again) {
    uint8_t sh[32], key[16];
    if (!crypto_.shared(priv_, apub, sh)) return;
    sessionKey(crypto_, sh, pub_, apub, key);
    uint8_t plain[kMaxFrame];
    if (sn - kTag > sizeof(plain) || !crypto_.open(key, nonce, sealed, sn, plain)) return;
    Creds c;
    if (!unpackCreds(plain, sn - kTag, c)) return;
    if (onAdopted && !onAdopted(c, from)) return;
    adopted_ = true;
    adoptedBy_ = from;
    memcpy(adoptedNonce_, nonce, kNonce);
    memcpy(key_, key, 16);
  }
  // Adopted: to, from, nonce, sealed 1
  uint8_t r[kHead + kAdoptedBody];
  head(r, Type::Adopted);
  uint8_t *p = r + kHead;
  put48(p, from);
  put48(p + 6, id_);
  uint8_t nn[kNonce];
  crypto_.random(nn, kNonce);
  memcpy(p + 12, nn, kNonce);
  const uint8_t one = 1;
  if (!crypto_.seal(key_, nn, &one, 1, p + 12 + kNonce)) return;
  radio_.send(r, sizeof(r));
}

// ---- Scout -------------------------------------------------------------------------------------

void Scout::setSelf(uint64_t id, const std::string &name, const std::string &cluster, uint8_t channel) {
  id_ = id, name_ = name, cluster_ = cluster, channel_ = channel;
}

void Scout::setOn(bool on) {
  on_ = on;
  if (!on) found_.clear();
}

void Scout::sendHere() {
  uint8_t b[kMaxFrame];
  head(b, Type::Here);
  uint8_t *p = b + kHead;
  put48(p, id_);
  p[6] = channel_;
  p[7] = cluster_.empty() ? 0 : 1;
  p += 8;
  p += putStr(p, name_, 32);
  p += putStr(p, cluster_, 32);
  radio_.send(b, static_cast<size_t>(p - b));
}

void Scout::sendAdopt() {
  radio_.send(frame_, frameLen_);
  lastSendMs_ = clock_.millis();
  job_.tries++;
}

void Scout::tick() {
  if (!on_) return;
  const uint32_t now = clock_.millis();
  if (now - lastHereMs_ >= kHereMs || !lastHereMs_) {
    lastHereMs_ = now ? now : 1;
    sendHere();
  }
  found_.erase(std::remove_if(found_.begin(), found_.end(), [&](const Found &f) { return now - f.lastSeenMs > kForgetMs; }),
               found_.end());
  if (job_.state == State::Sending && now - lastSendMs_ >= kAdoptRetryMs) {
    if (job_.tries >= kAdoptTries) job_.state = State::NoAnswer;
    else sendAdopt();
  }
}

void Scout::onFrame(const uint8_t *f, size_t n, int rssi) {
  if (!on_ || n < kHead || f[0] != kMagic0 || f[1] != kMagic1 || f[2] != kFormat) return;
  const uint8_t *b = f + kHead, *end = f + n;
  const size_t bn = n - kHead;
  switch (static_cast<Type>(f[3])) {
    case Type::Beacon: {
      if (bn < 6 + kPub) return;
      Found x;
      x.id = get48(b);
      memcpy(x.pub, b + 6, kPub);
      const uint8_t *p = b + 6 + kPub;
      if (!getStr(p, end, x.name, 32) || !getStr(p, end, x.board, 24) || !getStr(p, end, x.fw, 24)) return;
      // A beacon is unsigned and its text goes onto a page: only what a node could have sent
      x.name = access::hostText(x.name), x.board = access::plainText(x.board, 24), x.fw = access::plainText(x.fw, 24);
      x.rssi = rssi;
      x.lastSeenMs = clock_.millis();
      // Answer at once: it may be hopping, and is only on this channel a moment
      if (x.lastSeenMs - lastAnswerMs_ >= 150 || !lastAnswerMs_) {
        lastAnswerMs_ = x.lastSeenMs ? x.lastSeenMs : 1;
        sendHere();
      }
      const uint32_t stamp = x.lastSeenMs ? x.lastSeenMs : 1;
      auto it = std::find_if(found_.begin(), found_.end(), [&](const Found &o) { return o.id == x.id; });
      if (it != found_.end()) {
        if (memcmp(it->pub, x.pub, kPub)) {
          // Another key for this ID. The first one heard is kept (A-44): a beacon is unsigned, and
          // one that replaced the key got the Wi-Fi password and cluster key sealed to it. A node
          // that really restarted has a new key too: its old one goes quiet, the entry is dropped
          // after kForgetMs, and the new key is taken then.
          it->clashMs = stamp;
          break;
        }
        x.code = it->code, x.clashMs = it->clashMs;
        *it = x;
      } else {
        if (found_.size() >= 16) return;
        x.code = checkCode(crypto_, x.pub);
        found_.push_back(x);
        it = found_.end() - 1;
      }
      // Two nodes showing one name or one check code: one is made up to pass for the other (a key
      // giving a chosen six-digit code takes about a million tries to find)
      for (Found &o : found_)
        if (o.id != it->id && (o.name == it->name || o.code == it->code)) o.clashMs = it->clashMs = stamp;
      break;
    }
    case Type::Adopted: {
      if (bn != kAdoptedBody || get48(b) != id_ || job_.state != State::Sending || get48(b + 6) != job_.id) return;
      uint8_t one = 0;
      if (!crypto_.open(key_, b + 12, b + 12 + kNonce, 1 + kTag, &one) || one != 1) return;
      job_.state = State::Done;
      found_.erase(std::remove_if(found_.begin(), found_.end(), [&](const Found &o) { return o.id == job_.id; }),
                   found_.end());
      break;
    }
    default:
      break;
  }
}

bool Scout::clashed(uint64_t id) const {
  auto it = std::find_if(found_.begin(), found_.end(), [&](const Found &o) { return o.id == id; });
  return it != found_.end() && it->clash(clock_.millis());
}

bool Scout::adopt(uint64_t id, const Creds &c) {
  auto it = std::find_if(found_.begin(), found_.end(), [&](const Found &o) { return o.id == id; });
  if (!on_ || it == found_.end() || it->clash(clock_.millis())) return false;
  uint8_t plain[kMaxFrame];
  size_t pn = 0;
  if (!packCreds(c, plain, sizeof(plain), pn)) return false;
  if (kHead + 12 + kPub + kNonce + pn + kTag > kMaxFrame) return false;
  uint8_t priv[32], pub[kPub], sh[32];
  if (!crypto_.keyPair(priv, pub) || !crypto_.shared(priv, it->pub, sh)) return false;
  sessionKey(crypto_, sh, it->pub, pub, key_);
  memset(priv, 0, sizeof(priv));
  head(frame_, Type::Adopt);
  uint8_t *p = frame_ + kHead;
  put48(p, id);
  put48(p + 6, id_);
  memcpy(p + 12, pub, kPub);
  uint8_t *nonce = p + 12 + kPub;
  crypto_.random(nonce, kNonce);
  if (!crypto_.seal(key_, nonce, plain, pn, nonce + kNonce)) return false;
  memset(plain, 0, sizeof(plain));
  frameLen_ = kHead + 12 + kPub + kNonce + pn + kTag;
  job_ = Job();
  job_.id = id;
  job_.name = it->name;
  job_.state = State::Sending;
  sendAdopt();
  return true;
}

}  // namespace adopt
}  // namespace aether
