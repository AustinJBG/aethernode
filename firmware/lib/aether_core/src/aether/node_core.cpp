#include "node_core.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "sacn.h"
#include "version.h"

namespace aether {

namespace {
constexpr uint32_t kIdentifyHalfMs = 250;  // identify flashes on 250 ms, off 250 ms
}  // namespace

namespace {

bool sameValues(const FixtureValues &a, const FixtureValues &b) { return a == b; }

uint16_t firmwareNumber() {
  // "0.1.0" -> 0x0100 (major.minor in the two bytes Art-Net has)
  unsigned maj = 0, min = 0;
  const char *v = AETHER_FW_VERSION;
  while (*v >= '0' && *v <= '9') maj = maj * 10 + static_cast<unsigned>(*v++ - '0');
  if (*v == '.') v++;
  while (*v >= '0' && *v <= '9') min = min * 10 + static_cast<unsigned>(*v++ - '0');
  return static_cast<uint16_t>((maj & 0xff) << 8 | (min & 0xff));
}

}  // namespace

void NodeCore::applyConfig(const NodeConfig &cfg) {
  // Keep what each light was last sent, matched by light ID, so a patch edit doesn't resend
  std::vector<uint8_t> oldIds;
  for (size_t i = 0; i < patch_.size(); i++) oldIds.push_back(patch_[i].lightId);
  const std::vector<FixtureValues> oldPushed = pushed_;
  const std::vector<bool> oldEver = everPushed_;
  const uint32_t oldBlink = blinkUntil_;

  buildPatch(cfg, patch_);
  // Where each light was, so what's held for it moves with it (A-68, A-69, A-74)
  std::vector<int> from(patch_.size(), -1);
  for (size_t i = 0; i < patch_.size(); i++)
    for (size_t j = 0; j < oldIds.size(); j++)
      if (oldIds[j] == patch_[i].lightId) from[i] = static_cast<int>(j);
  merger_.remap(from);
  merger_.config().playbackPriority = cfg.localPriority;
  universe_ = cfg.universe;
  sacnOn_ = cfg.sacn;
  artnetOn_ = cfg.artnet;

  const std::vector<Pace> oldPace = pace_;
  const std::vector<bool> oldWait = waitForSource_;
  const std::vector<uint32_t> oldUntil = identifyUntil_, oldStart = identifyStart_;
  const std::vector<uint8_t> oldFlash = identifyFlash_;
  pushed_.assign(patch_.size(), FixtureValues());
  everPushed_.assign(patch_.size(), false);
  pace_.assign(patch_.size(), Pace());
  out_.assign(patch_.size(), FixtureValues());
  // A new light waits for a source before anything is sent to it; one that was already here
  // carries on as it was (it used to wait again, so a held light ignored Blackout and the masters
  // after any settings change)
  waitForSource_.assign(patch_.size(), true);
  // A Flash under way carries on and ends on time (it used to be forgotten while its white stayed
  // in the merge, so the light stayed white until it was flashed again)
  identifyUntil_.assign(patch_.size(), 0);
  identifyStart_.assign(patch_.size(), 0);
  identifyFlash_.assign(patch_.size(), 1);
  for (size_t i = 0; i < patch_.size(); i++) {
    const int j = from[i];
    if (j < 0) continue;
    const size_t k = static_cast<size_t>(j);
    if (k < oldPushed.size()) pushed_[i] = oldPushed[k], everPushed_[i] = oldEver[k];
    if (k < oldPace.size()) pace_[i] = oldPace[k];
    if (k < oldWait.size()) waitForSource_[i] = oldWait[k];
    if (k < oldUntil.size()) identifyUntil_[i] = oldUntil[k], identifyStart_[i] = oldStart[k], identifyFlash_[i] = oldFlash[k];
  }
  if (blinkUntil_) {  // the blink test follows its light, or ends with it
    blinkUntil_ = 0;
    for (size_t i = 0; i < patch_.size(); i++)
      if (from[i] >= 0 && static_cast<size_t>(from[i]) == blinkFixture_) blinkFixture_ = i, blinkUntil_ = oldBlink;
  }
  for (PerLight &p : per_) p.speed = 0;
  for (const FixtureConfig &f : cfg.fixtures)
    per_[f.lightId].speed = f.speed <= 100 ? f.speed : f.aputure ? cfg.aputureSpeed : cfg.bulbSpeed;
  info_.portAddress = static_cast<uint16_t>(universe_ > 0 ? universe_ - 1 : 0);
  groups_ = cfg.groups;
  // Forget levels of groups that are gone
  groupLevels_.erase(std::remove_if(groupLevels_.begin(), groupLevels_.end(),
                                    [&](const std::pair<uint8_t, uint8_t> &g) { return !findGroup(cfg, g.first); }),
                     groupLevels_.end());
  applySubmasters();
}

bool NodeCore::setGroupMaster(uint8_t groupId, uint8_t level) {
  if (std::none_of(groups_.begin(), groups_.end(), [&](const GroupConfig &g) { return g.id == groupId; })) return false;
  auto it = std::find_if(groupLevels_.begin(), groupLevels_.end(), [&](const std::pair<uint8_t, uint8_t> &g) { return g.first == groupId; });
  if (level == 255) {
    if (it != groupLevels_.end()) groupLevels_.erase(it);
  } else if (it != groupLevels_.end()) {
    it->second = level;
  } else {
    groupLevels_.push_back({groupId, level});
  }
  applySubmasters();
  return true;
}

uint8_t NodeCore::groupMaster(uint8_t groupId) const {
  for (const auto &g : groupLevels_)
    if (g.first == groupId) return g.second;
  return 255;
}

void NodeCore::applySubmasters() {
  merger_.resize();
  for (size_t i = 0; i < patch_.size(); i++) {
    uint32_t level = 255;
    for (const GroupConfig &g : groups_)
      if (std::find(g.lights.begin(), g.lights.end(), patch_[i].lightId) != g.lights.end())
        level = (level * groupMaster(g.id) + 127) / 255;
    merger_.setSubmaster(i, static_cast<uint8_t>(level));
  }
}

void NodeCore::setNetInfo(const uint8_t ip[4], const uint8_t mac[6], bool dhcp, const char *name) {
  memcpy(info_.ip, ip, 4);
  memcpy(info_.mac, mac, 6);
  info_.dhcp = dhcp;
  strncpy(shortName_, name, sizeof(shortName_) - 1);
  shortName_[sizeof(shortName_) - 1] = '\0';
  snprintf(longName_, sizeof(longName_), "AetherNode %s (%s)", AETHER_FW_LABEL, name);
}

size_t NodeCore::onUdp(uint16_t port, const uint8_t *buf, size_t len, const uint8_t srcIp[4], uint8_t *reply,
                       size_t replyCap) {
  if (port == sacn::kPort) {
    if (sacnOn_) onSacn(buf, len);
    return 0;
  }
  if (port == artnet::kPort && artnetOn_) {
    const uint16_t op = artnet::opcode(buf, len);
    if (op == artnet::kOpDmx) onArtDmx(buf, len, srcIp);
    else if (op == artnet::kOpPoll) return onArtPoll(reply, replyCap);
    else if (op == 0) stats_.badPackets++;
  }
  return 0;
}

void NodeCore::onSacn(const uint8_t *buf, size_t len) {
  sacn::DataPacket p;
  if (sacn::parse(buf, len, p) != sacn::ParseResult::Ok) {
    stats_.badPackets++;
    return;
  }
  if (p.preview) return;  // for visualisers only
  if (p.universe != universe_) {
    stats_.otherUniverse++;
    return;
  }
  SourceId id;
  memcpy(id.bytes, p.cid, 16);
  const uint32_t now = clock_.millis();
  // Sequence check per source and universe (E1.31 6.7.2). A source silent for the merge's timeout
  // starts afresh (A-129: a console that restarted or came back could be refused for up to 20
  // packets, as the count it last sent was kept for ever).
  SeqTrack *t = nullptr;
  size_t ti = 0;
  for (size_t k = 0; k < seq_.size(); k++)
    if (seq_[k].universe == p.universe && memcmp(seq_[k].cid, p.cid, 16) == 0) t = &seq_[k], ti = k;
  if (p.streamTerminated) {
    if (t) seq_.erase(seq_.begin() + static_cast<long>(ti));
    merger_.onTerminated(id);
    return;
  }
  const bool silent = t && now - t->lastMs >= merger_.config().timeoutMs;
  if (t && !silent && !sacn::sequenceAccepted(t->last, p.sequence)) {
    stats_.outOfOrder++;
    return;
  }
  if (!t) {
    if (seq_.size() >= Merger::kMaxSources * 2) seq_.erase(seq_.begin());
    SeqTrack n;
    memcpy(n.cid, p.cid, 16);
    n.universe = p.universe;
    seq_.push_back(n);
    t = &seq_.back();
  }
  t->last = p.sequence;
  t->lastMs = now;

  stats_.sacnPackets++;
  stats_.lastPacketMs = clock_.millis();
  if (p.startCode == sacn::kStartCodeDmx) {
    merger_.onUniverse(id, SourceKind::Sacn, p.sourceName, p.universe, p.priority, p.data, p.slotCount);
    if (inputTap && p.universe == universe_) inputTap(id, SourceKind::Sacn, p.sourceName, p.priority, p.data, p.slotCount);
  }
  else if (p.startCode == sacn::kStartCodePerAddressPriority)
    merger_.onPerAddressPriority(id, p.universe, p.data, p.slotCount);
}

void NodeCore::onArtDmx(const uint8_t *buf, size_t len, const uint8_t srcIp[4]) {
  artnet::DmxPacket p;
  if (!artnet::parseDmx(buf, len, p)) {
    stats_.badPackets++;
    return;
  }
  const uint16_t u = artnet::sacnUniverseFromPortAddress(p.portAddress);
  if (u != universe_) {
    stats_.otherUniverse++;
    return;
  }
  stats_.artnetPackets++;
  stats_.lastPacketMs = clock_.millis();
  char name[24];
  snprintf(name, sizeof(name), "Art-Net %u.%u.%u.%u", srcIp[0], srcIp[1], srcIp[2], srcIp[3]);
  merger_.onUniverse(SourceId::fromIp(srcIp), SourceKind::ArtNet, name, u, 0, p.data, p.length);
  if (inputTap && u == universe_) inputTap(SourceId::fromIp(srcIp), SourceKind::ArtNet, name, 0, p.data, p.length);
}

void NodeCore::injectUniverse(const SourceId &id, SourceKind kind, const char *name, uint8_t priority,
                              const uint8_t *slots, size_t n) {
  stats_.lastPacketMs = clock_.millis();
  merger_.onUniverse(id, kind, name, universe_, priority, slots, n);
}

void NodeCore::setRemote(bool on) {
  if (on == remote_) return;
  // Leading now: each light glides on from what it was showing, not from dark
  if (!on)
    for (size_t i = 0; i < patch_.size() && i < pace_.size(); i++) {
      const uint8_t lid = patch_[i].lightId;
      const FixtureValues was = hasRemote_[lid] ? remoteV_[lid] : pushed_[i];
      Pace &p = pace_[i];
      p.from = p.to = p.mixTo = p.out = was;
      p.moving = false;
      p.hold = false;
      p.sleepLookBy = 0;
      // Put to sleep by the last leader and still dark: it stays asleep (A-71)
      const bool dark = !was.dim || (!was.r && !was.g && !was.b && !was.w);
      if (hasRemote_[lid] && dark && (remoteSleep_[lid >> 5] >> (lid & 31) & 1u)) holdAsleep(lid);
    }
  for (uint32_t &w : remoteSleep_) w = 0;
  remote_ = on;
  forgetFires();
  hasRemote_.clear();
  for (size_t i = 0; i < everPushed_.size(); i++) everPushed_[i] = false;  // resend from the new source
}

void NodeCore::setRemoteValue(uint8_t lightId, const FixtureValues &v) {
  remoteV_[lightId] = v;
  hasRemote_[lightId] = true;
}

namespace {
bool bitOf(const uint32_t *b, uint8_t i) { return (b[i >> 5] >> (i & 31)) & 1u; }
void setBit(uint32_t *b, uint8_t i, bool on) {
  if (on) b[i >> 5] |= 1u << (i & 31);
  else b[i >> 5] &= ~(1u << (i & 31));
}
}  // namespace

namespace {
bool dark(const FixtureValues &v) { return !v.dim || (!v.r && !v.g && !v.b && !v.w); }
// 1% steps from a to b for one channel
int stepsOf(uint8_t a, uint8_t b) { return ((a > b ? a - b : b - a) * 100 + 254) / 255; }
uint8_t mixOf(uint8_t a, uint8_t b, int k, int n) {
  return static_cast<uint8_t>(a + ((static_cast<int>(b) - a) * k + (b >= a ? n / 2 : -n / 2)) / n);
}
}  // namespace

void NodeCore::fire(uint8_t lightId) {
  if (!lightId) return;
  setBit(fireAsked_, lightId, true);
  setBit(sleepAsked_, lightId, false);
  fireAny_ = true;
}

void NodeCore::sleep(uint8_t lightId) {
  if (!lightId) return;
  const int i = patch_.indexOfLight(lightId);
  if (i >= 0 && static_cast<size_t>(i) < pace_.size() && static_cast<size_t>(i) < merger_.fixtureCount())
    pace_[i].hold = true, pace_[i].sleepLook = merger_.merged(static_cast<size_t>(i)), pace_[i].sleepLookBy = 0;
  setBit(fireAsked_, lightId, true);
  setBit(sleepAsked_, lightId, true);
  fireAny_ = true;
  // Armed now, before the next tick looks at the light: a new lit look in that tick calls it off.
  // (It was armed after the look had been checked, so a sleep called off in the same tick, or by
  // a crossfade still moving, stayed armed and put the light to sleep at its next 0%, however
  // much later: A-70.)
  if (!remote_ && !noSend_[lightId]) setBit(sleepWait_, lightId, true);
}

void NodeCore::wake(uint8_t lightId) {
  if (!lightId) return;
  const int i = patch_.indexOfLight(lightId);
  if (i >= 0 && static_cast<size_t>(i) < pace_.size()) pace_[i].hold = false, pace_[i].sleepLookBy = 0;
  setBit(sleepWait_, lightId, false);
}

bool NodeCore::asleep(uint8_t lightId) const {
  const int i = patch_.indexOfLight(lightId);
  return lightId && i >= 0 && static_cast<size_t>(i) < pace_.size() && pace_[i].hold;
}

void NodeCore::holdAsleep(uint8_t lightId) {
  const int i = patch_.indexOfLight(lightId);
  if (!lightId || i < 0 || static_cast<size_t>(i) >= pace_.size()) return;
  const uint32_t by = clock_.millis() + kSleepLookMs;
  pace_[i].hold = true;
  pace_[i].sleepLookBy = by ? by : 1;
}

void NodeCore::setRemoteFire(uint8_t lightId, uint8_t count) {
  setBit(remoteSleep_, lightId, (count & 0x80) != 0);
  if (!count) {  // the leader never fired it: heard as such, so its first fire fires
    if (!bitOf(fireSeenSet_, lightId)) setBit(fireSeenSet_, lightId, true), per_[lightId].fireSeen = 0;
    return;
  }
  if (!bitOf(fireSeenSet_, lightId)) {
    setBit(fireSeenSet_, lightId, true);
    per_[lightId].fireSeen = count;
    return;
  }
  if (count == per_[lightId].fireSeen) return;
  per_[lightId].fireSeen = count;
  setBit(fireDue_, lightId, true);
  setBit(sleepDue_, lightId, (count & 0x80) != 0);
  fireAny_ = true;
}

void NodeCore::forgetFires() {
  for (uint32_t &w : fireSeenSet_) w = 0;
  for (uint32_t &w : fireDue_) w = 0;
}

void NodeCore::setSends(uint8_t lightId, bool on) {
  if (on == !noSend_[lightId]) return;
  noSend_[lightId] = !on;
  if (!on) return;
  const int i = patch_.indexOfLight(lightId);
  if (i >= 0 && static_cast<size_t>(i) < everPushed_.size()) everPushed_[static_cast<size_t>(i)] = false;
  // Another node was sending to it: what this driver last sent may not be what it shows (O-19: an
  // unchanged value went nowhere)
  drv_.resend(lightId);
}

size_t NodeCore::onArtPoll(uint8_t *reply, size_t cap) {
  if (!reply || cap < artnet::kPollReplySize) return 0;
  stats_.polls++;
  info_.shortName = shortName_;
  info_.longName = longName_;
  info_.report = "#0001 [0000] AetherNode OK";
  info_.firmwareVersion = firmwareNumber();
  return artnet::buildPollReply(info_, reply);
}

bool NodeCore::identify(uint8_t lightId, uint32_t ms, bool flash) {
  const int i = patch_.indexOfLight(lightId);
  if (i < 0) return false;
  FixtureValues white;
  white.dim = 255;
  white.w = 255;
  merger_.setDirect(SourceKind::Identify, static_cast<size_t>(i), white);
  uint32_t until = clock_.millis() + ms;
  if (until == 0) until = 1;
  identifyUntil_[static_cast<size_t>(i)] = until;
  identifyStart_[static_cast<size_t>(i)] = clock_.millis();
  identifyFlash_[static_cast<size_t>(i)] = flash;
  return true;
}

void NodeCore::stopIdentify(uint8_t lightId) {
  const int i = patch_.indexOfLight(lightId);
  if (!lightId || i < 0 || static_cast<size_t>(i) >= identifyUntil_.size()) return;
  merger_.releaseDirect(SourceKind::Identify, static_cast<size_t>(i));
  identifyUntil_[static_cast<size_t>(i)] = 0;
  if (blinkUntil_ && blinkFixture_ == static_cast<size_t>(i)) blinkUntil_ = 0;
}

void NodeCore::stopIdentify() {
  merger_.releaseAll(SourceKind::Identify);
  for (uint32_t &u : identifyUntil_) u = 0;
  blinkUntil_ = 0;
}

bool NodeCore::blinkTest(uint8_t lightId, uint8_t hz, uint32_t ms) {
  const int i = patch_.indexOfLight(lightId);
  if (i < 0 || hz < 1 || hz > 25) return false;
  stopIdentify();
  blinkFixture_ = static_cast<size_t>(i);
  blinkHalfMs_ = 500 / hz;
  blinkStart_ = clock_.millis();
  blinkUntil_ = blinkStart_ + ms;
  if (blinkUntil_ == 0) blinkUntil_ = 1;
  return true;
}

bool NodeCore::park(uint8_t lightId, const FixtureValues &v) {
  const int i = patch_.indexOfLight(lightId);
  if (i < 0) return false;
  merger_.setDirect(SourceKind::Park, static_cast<size_t>(i), v);
  return true;
}

bool NodeCore::unpark(uint8_t lightId) {
  const int i = patch_.indexOfLight(lightId);
  if (i < 0) return false;
  merger_.releaseDirect(SourceKind::Park, static_cast<size_t>(i));
  return true;
}

void NodeCore::releaseParks() { merger_.releaseAll(SourceKind::Park); }

bool NodeCore::receiving(uint32_t withinMs) const {
  return stats_.lastPacketMs != 0 && clock_.millis() - stats_.lastPacketMs < withinMs;
}

int NodeCore::pollUdp(UdpSocket &sock, uint16_t port, uint8_t *buf, size_t size, uint8_t *reply, size_t replyCap) {
  int n = 0;
  for (; n < kUdpPerPass; n++) {
    uint8_t from[4] = {0, 0, 0, 0};
    const int len = sock.recv(buf, size, from);
    if (len <= 0) break;
    if (static_cast<size_t>(len) >= size) {
      stats_.tooBig++;
      continue;
    }
    const size_t r = onUdp(port, buf, static_cast<size_t>(len), from, reply, replyCap);
    if (r) sock.send(from, artnet::kPort, reply, r);
  }
  return n;
}

void NodeCore::tick() {
  const uint32_t now = clock_.millis();
  if (drv_.cleared() != cleared_) {  // the driver dropped what it held: every value again (A-147)
    cleared_ = drv_.cleared();
    for (size_t i = 0; i < everPushed_.size(); i++) everPushed_[i] = false;
  }
  for (size_t i = 0; i < identifyUntil_.size(); i++)
    if (identifyUntil_[i] && static_cast<int32_t>(now - identifyUntil_[i]) >= 0) {
      merger_.releaseDirect(SourceKind::Identify, i);
      identifyUntil_[i] = 0;
    } else if (identifyUntil_[i] && identifyFlash_[i]) {
      // Flash: full white and off, 2 times a second, so it shows even on a light already at white
      FixtureValues v;
      if (((now - identifyStart_[i]) / kIdentifyHalfMs) % 2 == 0) v.dim = 255, v.w = 255;
      merger_.setDirect(SourceKind::Identify, i, v);
    }
  if (blinkUntil_) {
    if (static_cast<int32_t>(now - blinkUntil_) >= 0) {
      merger_.releaseDirect(SourceKind::Identify, blinkFixture_);
      blinkUntil_ = 0;
    } else if (blinkFixture_ < patch_.size()) {
      FixtureValues v;
      if (((now - blinkStart_) / blinkHalfMs_) % 2 == 0) v.dim = 255, v.w = 255;
      merger_.setDirect(SourceKind::Identify, blinkFixture_, v);
    }
  }

  merger_.tick();
  for (size_t i = 0; i < patch_.size() && i < merger_.fixtureCount(); i++) {
    const uint8_t lid = patch_[i].lightId;
    if (remote_) {  // the leader's values, already glided
      if (noSend_[lid] || !hasRemote_[lid]) continue;
      const uint8_t was = per_[lid].shown;
      per_[lid].shown = dark(remoteV_[lid]) ? 0 : static_cast<uint8_t>((remoteV_[lid].dim * 100u + 254u) / 255u);
      // A sleep glides down: a level going up again means the leader called it off (A-70)
      if (per_[lid].shown > was) setBit(sleepWait_, lid, false);
      push(lid, i, remoteV_[lid], now);
      continue;
    }
    // The look, glided at the light's speed (for every light: a leader sends them all), then what
    // goes over it. Asleep, it's held at 0 until its look changes; a new lit look calls off a
    // sleep that hasn't happened yet.
    FixtureValues look = merger_.merged(i);
    Pace &pc = pace_[i];
    if (pc.hold && pc.sleepLookBy) {  // (holdAsleep) the look it sleeps under: the first lit one
      pc.sleepLook = look;
      if (!dark(look) || static_cast<int32_t>(now - pc.sleepLookBy) >= 0) pc.sleepLookBy = 0;
    }
    if (pc.hold && !sameValues(look, pc.sleepLook)) {
      pc.hold = false;
      if (!dark(look)) setBit(sleepWait_, lid, false);
    }
    if (pc.hold) look.dim = 0;
    out_[i] = merger_.finish(i, paced(lid, i, look, now), now);
    // What the light shows, masters and all (a sleep waits for 0)
    per_[lid].shown = dark(out_[i]) ? 0 : static_cast<uint8_t>((out_[i].dim * 100u + 254u) / 255u);
    if (noSend_[lid]) continue;  // another node of the cluster sends to it
    const FixtureValues &v = out_[i];
    const bool controlled = merger_.controlled(i);
    if (waitForSource_[i]) {
      // Nothing live yet (a new light, or since the restart): leave the bulb as it is. Blackout
      // still reaches it: blackout means dark, whatever the bulb was showing.
      if (!controlled && !merger_.blackout()) continue;
      if (controlled) waitForSource_[i] = false;
    }
    push(lid, i, v, now);
  }
  // Fires, after the values so the light fires its new look. Asked here: the count goes up (a
  // leader sends it on) and the light fires if it's ours; heard from the leader: it fires if ours.
  if (fireAny_) {
  fireAny_ = false;
  for (int l = 1; l < 256; l++) {
    const uint8_t lid = static_cast<uint8_t>(l);
    if (bitOf(fireAsked_, lid)) {
      setBit(fireAsked_, lid, false);
      const bool sl = bitOf(sleepAsked_, lid);
      // 1-127 (0 stays "never"), and whether it's a sleep
      per_[lid].fireCount = static_cast<uint8_t>(((per_[lid].fireCount & 0x7F) % 127 + 1) | (sl ? 0x80 : 0));
      // (a sleep was armed when it was asked for, in sleep())
      if (!remote_ && !noSend_[lid] && !sl) drv_.fire(lid);
    }
    if (bitOf(fireDue_, lid)) {
      setBit(fireDue_, lid, false);
      if (remote_ && !noSend_[lid]) {
        if (bitOf(sleepDue_, lid)) setBit(sleepWait_, lid, true);
        else drv_.fire(lid);
      }
    }
  }
  }
  // Sleeps, once the light is at 0
  for (int w = 0; w < 8; w++)
    for (int b = 0; sleepWait_[w] && b < 32; b++) {
      const uint8_t lid = static_cast<uint8_t>(w * 32 + b);
      if (!bitOf(sleepWait_, lid) || per_[lid].shown) continue;
      setBit(sleepWait_, lid, false);
      drv_.sleep(lid);
    }
}

void NodeCore::push(uint8_t lightId, size_t i, const FixtureValues &o, uint32_t now) {
  (void)now;
  if (everPushed_[i] && sameValues(o, pushed_[i])) return;
  drv_.setFixture(lightId, o);
  pushed_[i] = o;
  everPushed_[i] = true;
}

FixtureValues NodeCore::paced(uint8_t lightId, size_t i, const FixtureValues &v, uint32_t now) {
  Pace &p = pace_[i];
  const uint8_t sp = per_[lightId].speed;
  auto settle = [&]() {
    p.from = p.to = p.mixTo = p.out = v;
    p.moving = false;
    per_[lightId].shown = dark(v) ? 0 : static_cast<uint8_t>((v.dim * 100u + 254u) / 255u);
    return v;
  };
  // As set: no speed, an effect (sent again it starts over), a flash to find the light.
  // (After a restart it starts from dark, so the first value comes up at its speed too.)
  if (!sp || v.fxEffect() || (i < identifyUntil_.size() && identifyUntil_[i]) || (blinkUntil_ && blinkFixture_ == i))
    return settle();
  // The glide keeps time in the clock's low 16 bits (Pace::stepMs): t - stepMs comes out right
  // across their wrap, and the clock's own, only while a step (per: 1,000 ms at most, at 1%/s) and
  // the time between two ticks stay below 65,536 ms. A speed below 1%/s needs a wider clock (T-25,
  // test_speed_across_clock_wraps).
  const uint16_t per = static_cast<uint16_t>(1000u / sp);
  const uint16_t t = static_cast<uint16_t>(now);
  if (!(v == p.to)) {  // a new value: glide there from where it is
    p.from = p.out;
    p.to = p.mixTo = v;
    // From dark only the intensity comes up (in the new colour); to dark only it goes down
    if (dark(p.from) && dark(v)) return settle();  // nothing to see
    if (dark(p.from)) p.from = v, p.from.dim = 0;
    else if (dark(v)) p.mixTo = p.from, p.mixTo.dim = 0;
    // Colour temperature and tint 0 mean "the light's own": no glide to or from them
    if (!p.from.ct || !p.mixTo.ct) p.from.ct = p.mixTo.ct;
    if (!p.from.gm || !p.mixTo.gm) p.from.gm = p.mixTo.gm;
    const FixtureValues &a = p.from, &b = p.mixTo;
    int n = std::max({stepsOf(a.dim, b.dim), stepsOf(a.r, b.r), stepsOf(a.g, b.g), stepsOf(a.b, b.b),
                      stepsOf(a.w, b.w), stepsOf(a.ct, b.ct), stepsOf(a.gm, b.gm)});
    p.steps = static_cast<uint8_t>(n > 100 ? 100 : n);
    p.k = 0;
    if (!p.moving) p.moving = true, p.stepMs = static_cast<uint16_t>(t - per);  // its first step at once
  }
  if (!p.moving) return p.out;
  if (!p.steps) return settle();
  const uint16_t gone = static_cast<uint16_t>(t - p.stepMs);
  if (gone >= per) {
    const int n = gone / per;
    p.stepMs = static_cast<uint16_t>(p.stepMs + n * per);
    p.k = static_cast<uint8_t>(std::min(p.k + n, static_cast<int>(p.steps)));
  }
  if (p.k >= p.steps) return settle();
  const FixtureValues &a = p.from, &b = p.mixTo;
  FixtureValues o = v;  // the effect byte as set
  o.dim = mixOf(a.dim, b.dim, p.k, p.steps);
  o.r = mixOf(a.r, b.r, p.k, p.steps), o.g = mixOf(a.g, b.g, p.k, p.steps), o.b = mixOf(a.b, b.b, p.k, p.steps);
  o.w = mixOf(a.w, b.w, p.k, p.steps);
  o.ct = mixOf(a.ct, b.ct, p.k, p.steps), o.gm = mixOf(a.gm, b.gm, p.k, p.steps);
  p.out = o;
  per_[lightId].shown = static_cast<uint8_t>((o.dim * 100u + 254u) / 255u);
  return o;
}

}  // namespace aether
