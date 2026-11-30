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

  if (!force) {
    const bool same = s.pending ? (s.cmd == cmd) : (s.everSent && s.lastSent == cmd);
    if (same) {
      skipped_++;
      return;
    }
  }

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
  s.refreshStage = 0;
  s.setAtMs = now;
}

// A value's last transmission went out: schedule its next refresh, if any
void BrMeshDriver::settled(Slot &s, uint32_t now) {
  const bool wasRefresh = s.refreshing;
  s.refreshing = false;
  const uint8_t done = wasRefresh ? s.refreshStage : 0;  // refreshes done so far
  s.refreshStage = 0;
  if (done < 1 && tun_.refresh1Ms) {
    s.refreshStage = 1;
    s.refreshAtMs = now + tun_.refresh1Ms;
  } else if (done < 2 && tun_.refresh2Ms) {
    s.refreshStage = 2;
    s.refreshAtMs = now + tun_.refresh2Ms;
  }
}

// Nothing new is waiting: queue the next light whose refresh is due (round-robin from a cursor)
void BrMeshDriver::queueRefresh(uint32_t now) {
  for (int n = 0; n < 255; n++) {
    const uint8_t id = refreshCursor_;
    refreshCursor_ = refreshCursor_ == 255 ? 1 : refreshCursor_ + 1;
    Slot *sp = slots_.find(id);  // (a light never sent to has nothing to refresh)
    if (!sp) continue;
    Slot &s = *sp;
    if (s.refreshStage && !s.pending && s.encoded && static_cast<int32_t>(now - s.refreshAtMs) >= 0) {
      s.pending = true;
      s.refreshing = true;
      s.sendsLeft = 1;
      order_.push_back(id);
      refreshes_++;
      return;
    }
  }
}

bool BrMeshDriver::pickNext(uint32_t now, uint8_t &id) {
  for (auto it = order_.begin(); it != order_.end(); ++it) {
    const Slot &s = slots_[*it];
    if (tun_.perLightMinIntervalMs == 0 || !s.everSent ||
        now - s.lastSendAtMs >= tun_.perLightMinIntervalMs) {
      id = *it;
      order_.erase(it);
      return true;
    }
  }
  return false;
}

void BrMeshDriver::startSend(uint8_t id, uint32_t now) {
  Slot &s = slots_[id];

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
    errors_++;
    order_.push_front(id);  // try again after the gap
    state_ = State::Gap;
    stateStartMs_ = now;
    return;
  }

  sends_++;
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

  if (s.sendsLeft > 1) {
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
  if (state_ == State::Advertising && now - stateStartMs_ >= tun_.advDurationMs) {
    adv_.stop();
    state_ = State::Gap;
    stateStartMs_ = now;
  }
  if (state_ == State::Gap && now - stateStartMs_ >= tun_.gapMs) state_ = State::Idle;
  if (state_ != State::Idle || paused_) return;
  if (order_.empty() && raw_.empty() && (tun_.refresh1Ms || tun_.refresh2Ms)) queueRefresh(now);
  const bool rawFirst = !raw_.empty() && (rawTurn_ || order_.empty());
  if (rawFirst) {
    rawTurn_ = false;
    startRaw(now);
    return;
  }
  if (!order_.empty()) {
    uint8_t id;
    if (pickNext(now, id)) {
      rawTurn_ = true;
      startSend(id, now);
    } else if (!raw_.empty()) {
      startRaw(now);  // every light is held by its minimum interval
    }
  }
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
    errors_++;
    state_ = State::Gap;  // keep it queued and try again after the gap
    stateStartMs_ = now;
    return;
  }
  raw_.pop_front();
  sends_++;
  state_ = State::Advertising;
  stateStartMs_ = now;
}

void BrMeshDriver::clearQueue() {
  for (uint8_t id : order_) slots_[id].pending = false;
  for (Slot &s : slots_) s.refreshStage = 0, s.refreshing = false;
  order_.clear();
  raw_.clear();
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
