#include "brmesh_driver.h"

#include <algorithm>

#include "channel_map.h"

namespace aether {

bool BrMeshDriver::begin() {
  begun_ = adv_.begin();
  return begun_;
}

void BrMeshDriver::setFixture(uint16_t id, const FixtureValues &values) {
  if (id == 0 || id > 255) return;
  send(static_cast<uint8_t>(id), mapBrMesh5ch(values, white_[id], tint_[id]), false);
}

void BrMeshDriver::send(uint8_t lightId, const LightCommand &cmd, bool force) {
  if (lightId == 0) return;
  Slot &s = slots_[lightId];
  const uint32_t now = clock_.millis();

  if (!force && !s.forceNext) {
    const bool same = s.pending ? (s.cmd == cmd) : (s.everSent && s.lastSent == cmd);
    if (same) {
      skipped_++;
      return;
    }
  }
  s.forceNext = false;

  if (s.pending) {
    // Newest wins: replace in place, keep its place in the round-robin order.
    if (!s.firstSendDone) superseded_++;
  } else {
    order_.push_back(lightId);
    maxDepth_ = std::max<uint32_t>(maxDepth_, static_cast<uint32_t>(order_.size()));
  }
  s.pending = true;
  s.cmd = cmd;
  s.sendsLeft = std::max<uint8_t>(1, tun_.repeat);
  s.encoded = false;
  s.firstSendDone = false;
  s.refreshing = false;
  s.keeping = false;
  s.refreshStage = 0;
  s.setAtMs = now;
}

void BrMeshDriver::resend(uint16_t id) {
  if (id == 0 || id > 255) return;
  if (Slot *s = slots_.find(static_cast<uint8_t>(id))) s->forceNext = true;
}

// Queues the next settled light whose last send is keepAliveMs old (round-robin from a cursor).
// Only called when nothing else is waiting.
bool BrMeshDriver::queueKeepAlive(uint32_t now) {
  for (int n = 0; n < 255; n++) {
    const uint8_t id = keepCursor_;
    keepCursor_ = keepCursor_ == 255 ? 1 : keepCursor_ + 1;
    Slot *sp = slots_.find(id);
    if (!sp) continue;
    Slot &s = *sp;
    if (s.everSent && s.encoded && !s.pending && !s.refreshStage && now - s.lastSendAtMs >= tun_.keepAliveMs) {
      s.pending = true;
      s.keeping = true;
      s.sendsLeft = 1;
      s.encoded = false;  // a fresh sequence number (see the header: a resend that copies a
                          // packet the bulb dropped is dropped too)
      order_.push_back(id);
      keepAlives_++;
      return true;
    }
  }
  return false;
}

void BrMeshDriver::refused(uint32_t now) {
  errors_++;
  if (!failStreak_) failSince_ = now;
  if (failStreak_ < 255) failStreak_++;
  uint32_t gap = tun_.gapMs ? tun_.gapMs : 1;
  for (uint8_t i = 1; i < failStreak_ && gap < kMaxRetryGapMs; i++) gap *= 2;
  retryGapMs_ = gap < kMaxRetryGapMs ? gap : kMaxRetryGapMs;
  state_ = State::Gap;
  stateStartMs_ = now;
}

// A value's last transmission went out: schedule its next refresh, if any
void BrMeshDriver::settled(Slot &s, uint32_t now) {
  const bool wasRefresh = s.refreshing;
  s.refreshing = false;
  const uint8_t done = wasRefresh ? s.refreshStage : 0;  // refreshes done so far
  s.refreshStage = 0;
  const uint16_t after[3] = {tun_.refresh1Ms, tun_.refresh2Ms, tun_.refresh3Ms};
  for (uint8_t k = done; k < 3; k++)
    if (after[k]) {
      s.refreshStage = static_cast<uint8_t>(k + 1);
      s.refreshAtMs = now + after[k];
      return;
    }
}

// Queues the next light whose refresh has been due for `lateMs` (round-robin from a cursor), at
// the back of the queue. first: at the front, and only a refresh that every light now waiting has
// been sent to since it came due (they've had their turn; a value still waiting for its doesn't
// get a refresh put ahead of it). False if there's none.
bool BrMeshDriver::queueRefresh(uint32_t now, uint32_t lateMs, bool first) {
  uint32_t waited = lateMs;  // the longest a waiting light has gone without a send
  if (first)
    for (uint8_t q : order_) {
      const Slot *w = slots_.find(q);
      if (!w || !w->everSent) return false;  // a light's first value
      waited = std::max(waited, now - w->lastSendAtMs);
    }
  for (int n = 0; n < 255; n++) {
    const uint8_t id = refreshCursor_;
    refreshCursor_ = refreshCursor_ == 255 ? 1 : refreshCursor_ + 1;
    Slot *sp = slots_.find(id);  // (a light never sent to has nothing to refresh)
    if (!sp) continue;
    Slot &s = *sp;
    if (s.refreshStage && !s.pending && s.encoded && static_cast<int32_t>(now - s.refreshAtMs) >= static_cast<int32_t>(waited)) {
      s.pending = true;
      s.refreshing = true;
      s.sendsLeft = 1;
      s.encoded = false;  // a fresh sequence number
      if (first) order_.push_front(id);
      else order_.push_back(id);
      refreshes_++;
      return true;
    }
  }
  return false;
}

bool BrMeshDriver::pickNext(uint32_t now, uint8_t &id) {
  for (size_t i = 0; i < order_.size(); i++) {
    const Slot &s = slots_[order_[i]];
    if (tun_.perLightMinIntervalMs == 0 || !s.everSent ||
        now - s.lastSendAtMs >= tun_.perLightMinIntervalMs) {
      id = order_[i];
      order_.eraseAt(i);
      return true;
    }
  }
  return false;
}

void BrMeshDriver::startSend(uint8_t id, uint32_t now) {
  Slot &s = slots_[id];
  const bool refresh = s.refreshing || s.keeping;

  if (!s.encoded) {
    uint8_t payload[fastcon::kPayloadSize];
    const size_t n = encoder_.encodeSingle(id, s.cmd, payload);
    if (n == 0) {
      // No mesh key: nothing can be sent. Drop it rather than retrying forever.
      errors_++;
      s.pending = false;
      return;
    }
    s.advLen = static_cast<uint8_t>(fastcon::Encoder::buildAdv(payload, n, s.adv, tun_.advLength));
    s.encoded = true;
  }

  AdvParams p;
  p.intervalMin = tun_.advIntervalMin;
  p.intervalMax = std::max(tun_.advIntervalMin, tun_.advIntervalMax);
  if (!adv_.start(s.adv, s.advLen, p)) {
    order_.push_front(id);  // try again after the gap
    refused(now);
    return;
  }
  failStreak_ = 0, retryGapMs_ = 0;

  // A rush: a new value's first send is short while it lasts (O-10)
  if (tun_.busyDurMs && tun_.refresh1Ms && order_.size() >= tun_.busyQueue) rush_ = true;
  const bool shortSend = rush_ && tun_.busyDurMs && tun_.refresh1Ms && !refresh && !s.keeping && !s.firstSendDone;
  burstMs_ = shortSend ? std::min(tun_.busyDurMs, tun_.advDurationMs) : tun_.advDurationMs;

  sends_++;
  if (!refresh && busySlots_ < 255) busySlots_++;
  if (!s.firstSendDone) {
    s.firstSendDone = true;
    valuesSent_++;
    const uint32_t lat = now - s.setAtMs;
    if (valuesSent_ == 1 || lat < latMin_) latMin_ = lat;
    if (lat > latMax_) latMax_ = lat;
    latSum_ += lat;
  }
  s.everSent = true;
  s.lastSent = s.cmd;
  s.lastSendAtMs = now;

  if (s.keeping) {  // the value it had: its refreshes were done long ago
    s.keeping = false;
    s.pending = false;
  } else if (s.sendsLeft > 1) {
    s.sendsLeft--;
    order_.push_back(id);  // repeat, interleaved with the other lights
  } else {
    s.pending = false;
    settled(s, now);
  }

  state_ = State::Advertising;
  stateStartMs_ = now;
}

void BrMeshDriver::tick() {
  const uint32_t now = clock_.millis();
  // Fall through the states in one tick, so the next command starts exactly duration + gap later.
  if (state_ == State::Advertising && now - stateStartMs_ >= burstMs_) {
    adv_.stop();
    state_ = State::Gap;
    stateStartMs_ = now;
  }
  if (state_ == State::Gap && now - stateStartMs_ >= gapNow()) state_ = State::Idle;
  if (state_ != State::Idle || paused_) return;
  if (order_.empty()) rush_ = false;
  if (tun_.refresh1Ms || tun_.refresh2Ms) {
    if (order_.empty() && raw_.empty()) {
      busySlots_ = 0;
      queueRefresh(now, 0, false);
    } else if (busySlots_ >= kRefreshEvery - 1 && queueRefresh(now, kRefreshLateMs, true)) {
      busySlots_ = 0;  // new values have had their slots: this one is a well overdue refresh's
    }
  }
  if (tun_.keepAliveMs && keepOk_ && order_.empty() && raw_.empty()) queueKeepAlive(now);
  const bool rawFirst = !raw_.empty() && (rawTurn_ || order_.empty());
  if (rawFirst) {
    rawTurn_ = false;
    startRaw(now);
    return;
  }
  if (!order_.empty()) {
    uint8_t id;
    if (tun_.groupSend && tryGroupSend(now)) {
      rawTurn_ = true;
    } else if (pickNext(now, id)) {
      rawTurn_ = true;
      startSend(id, now);
    } else if (!raw_.empty()) {
      startRaw(now);  // every light is held by its minimum interval
    }
  }
}

bool BrMeshDriver::tryGroupSend(uint32_t now) {
  // Every light known here either waits for value X or already has X, and at least two wait.
  // A refresh or keep-alive waiting counts like a new value: the group packet does its job.
  const LightCommand *x = nullptr;
  size_t waiting = 0;
  for (const Slot &s : slots_) {
    if (s.pending) {
      if (x && !(s.cmd == *x)) return false;
      if (!x) x = &s.cmd;
      waiting++;
    }
  }
  if (!x || waiting < 2) return false;
  for (const Slot &s : slots_)
    if (!s.pending && !(s.everSent && s.lastSent == *x)) return false;

  uint8_t payload[fastcon::kPayloadSize];
  const size_t n = encoder_.encodeAddressed(tun_.groupKind, tun_.groupAddr, 0, *x, payload);
  if (n == 0) return false;  // no mesh key: the single path drops them
  const size_t advLen = fastcon::Encoder::buildAdv(payload, n, groupAdv_, tun_.advLength);
  AdvParams p;
  p.intervalMin = tun_.advIntervalMin;
  p.intervalMax = std::max(tun_.advIntervalMin, tun_.advIntervalMax);
  if (!adv_.start(groupAdv_, advLen, p)) {
    refused(now);  // everything stays queued
    return true;
  }
  failStreak_ = 0, retryGapMs_ = 0;

  const LightCommand cmd = *x;
  bool anyNew = false;
  for (Slot &s : slots_) {
    if (!s.pending) continue;
    const bool refresh = s.refreshing || s.keeping;
    if (!refresh) anyNew = true;
    if (!s.firstSendDone) {
      s.firstSendDone = true;
      valuesSent_++;
      const uint32_t lat = now - s.setAtMs;
      if (valuesSent_ == 1 || lat < latMin_) latMin_ = lat;
      if (lat > latMax_) latMax_ = lat;
      latSum_ += lat;
    }
    s.everSent = true;
    s.lastSent = cmd;
    s.lastSendAtMs = now;
    s.pending = false;
    // A refresh or keep-alive re-encodes its own single packet (they set encoded = false first);
    // this only marks the light as one that has a value to refresh. Repeats aren't kept: the
    // group packet is its one send.
    s.encoded = true;
    s.advLen = 0;
    if (s.keeping) s.keeping = false;
    else settled(s, now);
  }
  order_.clear();

  burstMs_ = tun_.advDurationMs;  // one packet for all of them: no need to hurry it
  sends_++;
  groupSends_++;
  if (anyNew && busySlots_ < 255) busySlots_++;
  state_ = State::Advertising;
  stateStartMs_ = now;
  return true;
}

bool BrMeshDriver::sendRaw(const uint8_t payload[fastcon::kPayloadSize]) {
  if (raw_.size() >= kMaxRaw) return false;
  RawPacket p;
  for (size_t i = 0; i < fastcon::kPayloadSize; i++) p.payload[i] = payload[i];
  raw_.push_back(p);
  return true;
}

void BrMeshDriver::startRaw(uint32_t now) {
  RawPacket p = raw_.front();
  uint8_t adv[fastcon::kMaxAdvSize];
  const size_t len = fastcon::Encoder::buildAdv(p.payload, fastcon::kPayloadSize, adv, tun_.advLength);
  AdvParams params;
  params.intervalMin = tun_.advIntervalMin;
  params.intervalMax = std::max(tun_.advIntervalMin, tun_.advIntervalMax);
  if (!adv_.start(adv, len, params)) {
    refused(now);  // keep it queued and try again after the gap
    return;
  }
  failStreak_ = 0, retryGapMs_ = 0;
  raw_.pop_front();
  burstMs_ = tun_.advDurationMs;
  sends_++;
  if (busySlots_ < 255) busySlots_++;
  state_ = State::Advertising;
  stateStartMs_ = now;
}

void BrMeshDriver::clearQueue() {
  for (uint8_t id : order_) slots_[id].pending = false;
  for (Slot &s : slots_) s.refreshStage = 0, s.refreshing = false, s.keeping = false, s.forceNext = true;
  order_.clear();
  raw_.clear();
  cleared_++;  // NodeCore sends every value again (forceNext: even the ones it had sent)
}

void BrMeshDriver::resetStats() {
  refreshes_ = 0;
  sends_ = valuesSent_ = superseded_ = skipped_ = errors_ = 0;
  maxDepth_ = static_cast<uint32_t>(order_.size());
  latMin_ = latMax_ = 0;
  latSum_ = 0;
}

bool BrMeshDriver::lastSent(uint8_t lightId, LightCommand &out) const {
  const Slot &s = slots_[lightId];
  if (!s.everSent) return false;
  out = s.lastSent;
  return true;
}

DriverStatus BrMeshDriver::status() const {
  DriverStatus st;
  st.name = "brmesh";
  st.ready = begun_ && encoder_.hasMeshKey();
  st.sends = sends_;
  st.valuesSent = valuesSent_;
  st.superseded = superseded_;
  st.skippedUnchanged = skipped_;
  st.errors = errors_;
  st.queueDepth = static_cast<uint32_t>(order_.size());
  st.maxQueueDepth = maxDepth_;
  st.latencyMinMs = latMin_;
  st.latencyMaxMs = latMax_;
  st.latencyAvgMs = valuesSent_ ? static_cast<uint32_t>(latSum_ / valuesSent_) : 0;
  return st;
}

}  // namespace aether
