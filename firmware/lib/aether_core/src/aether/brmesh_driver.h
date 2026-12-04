// BR Mesh (FastCon over BLE advertising) output driver. Pure C++: the radio and clock are
// injected, so the scheduler runs in native tests.
//
// Scheduler: one pending slot per light, served round-robin. A newer value for a light replaces
// its queued value in place (newest wins, stale values are discarded). A per-light minimum
// interval stops one busy light starving the rest. Each value can be sent `repeat` times,
// interleaved with the other lights.
//
// Refresh: a bulb misses the odd command, and a light that then stops changing (Out, the end of a
// fade, a blink) would stay wrong. So once a light's value has settled, it goes out again
// refresh1Ms, refresh2Ms and then refresh3Ms after its last send. Each refresh and keep-alive is
// encoded again, with a fresh sequence number (0.33.2): they used to copy the first send byte for
// byte, and a bulb that had dropped that packet (as a duplicate of a sequence number it had
// heard, it seems: the counter wraps every 254 packets, about every 6 s in a fade) dropped every
// copy too, and caught up only when its sequence memory ran out, about 12-15 s later. Refreshes use the air time nothing else
// wants: they go out when no new value is waiting. One exception: while other lights keep
// changing (an effect, a chase) there is always a new value waiting, and a refresh would wait for
// as long as the effect ran, so a bulb that missed its cue to black stayed lit. A refresh that is
// kRefreshLateMs overdue takes one slot in kRefreshEvery, once every light now waiting has been
// sent to since it came due. It never goes ahead of a value that hasn't had its turn.
//
// Keep-alive (A-107): after those two, nothing went out to a light whose value didn't change, so
// a bulb that lost power and came back during a held look stayed in its own state until the
// value next changed. With keepAliveMs set, each settled light's value goes out again that often,
// in turn, only when nothing else wants the radio (no new value, no refresh, no raw packet, and
// the router says no Aputure message is waiting).
//
// A radio that refuses (A-108): a failed start is tried again after a gap that doubles from gapMs
// up to kMaxRetryGapMs, so a controller that has stopped answering doesn't hold the loop in its
// timeouts on every pass. failingForMs() says how long it has refused; main.cpp restarts the
// node when the controller has been gone too long.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "by_light.h"
#include "channel_map.h"
#include "fastcon_codec.h"
#include "hal.h"
#include "light_command.h"
#include "output_driver.h"
#include "ring.h"

namespace aether {

struct BrMeshTunables {
  uint16_t advDurationMs = 50;        // "burst length": how long each command is advertised
  uint16_t gapMs = 10;                // gap between commands
  uint16_t advIntervalMin = 0x20;     // 0.625 ms units
  uint16_t advIntervalMax = 0x40;
  uint8_t repeat = 1;                 // transmissions per value (1-5)
  uint16_t refresh1Ms = 0;            // resend a settled value this long after its last send (0 = off)
  uint16_t refresh2Ms = 0;            // and again this long after that (0 = off)
  uint16_t refresh3Ms = 0;            // and once more this long after that (0 = off)
  uint16_t perLightMinIntervalMs = 0; // min time between transmissions to the same light
  uint16_t keepAliveMs = 0;           // idle: each settled light's value again this often (0 = off)
  // A rush (O-10): once busyQueue or more lights are waiting, each new value's first send is this
  // short (0 = off) until the queue has emptied; refresh1 repairs a light that missed it. A cue
  // across 16 bulbs reached the last 0.9 s after the first, a visible ripple. Needs refresh1Ms.
  uint16_t busyDurMs = 0;
  uint8_t busyQueue = 4;
  // In a rush, the gap between commands (0 = gapMs). Several bulbs dimmed together get their
  // values one after another; the gap is most of what isn't air time, so a shorter one brings the
  // last bulb's value sooner (8 bulbs at 20 ms + 10 ms gap: 240 ms for a pass; with 3 ms, 184 ms)
  uint16_t busyGapMs = 0;
  fastcon::AdvLength advLength = fastcon::AdvLength::Esphome;  // AD length byte, see protocol-notes
  // Group send (0.35.0, off by default; docs/protocol-notes.md "Group commands"): when every light
  // this driver knows is waiting for the same value (or already has it), one packet with this
  // layout goes out instead of one per light. The layout is whichever 'gx' candidate the bulbs
  // obey. The packet reaches every bulb paired into the group, so turn it on only where this node
  // drives all of them. Refreshes and keep-alives stay single-light packets.
  bool groupSend = false;
  uint8_t groupKind = 4;  // low nibble of the first data byte (2 is the single-light command)
  uint8_t groupAddr = 1;  // the byte after it (the pairing group ID for kind 4)
};

class BrMeshDriver : public OutputDriver {
 public:
  BrMeshDriver(Advertiser &adv, const Clock &clock) : adv_(adv), clock_(clock) {}

  // OutputDriver
  bool begin() override;
  void setFixture(uint16_t id, const FixtureValues &values) override;  // change-only
  void tick() override;
  DriverStatus status() const override;

  void setMeshKey(const uint8_t key[4]) { encoder_.setMeshKey(key); }
  bool hasMeshKey() const { return encoder_.hasMeshKey(); }

  // Queue a command for one light. force=false skips it if the light already has (or is about
  // to get) this exact state.
  void send(uint8_t lightId, const LightCommand &cmd, bool force);

  // Where a light's white comes from (default: auto)
  void setWhiteSource(uint8_t lightId, WhiteSource w, RgbWhite tint = {}) {
    white_[lightId] = w;
    tint_[lightId] = tint;
  }

  BrMeshTunables &tunables() { return tun_; }
  const BrMeshTunables &tunables() const { return tun_; }

  // Queue an already-encoded 24-byte payload (wake, provision). Served ahead of light commands,
  // alternating with them so lights keep moving. Returns false if the raw queue is full.
  bool sendRaw(const uint8_t payload[fastcon::kPayloadSize]);
  size_t rawQueueDepth() const { return raw_.size(); }

  fastcon::Encoder &encoder() { return encoder_; }

  bool isPending(uint8_t lightId) const { return slots_[lightId].pending; }
  // Paused: finishes what's on air but starts nothing (another driver has the radio's turn)
  void setPaused(bool p) { paused_ = p; }
  bool onAir() const { return state_ == State::Advertising; }
  bool idle() const { return order_.empty() && raw_.empty() && state_ == State::Idle; }
  size_t queueDepth() const { return order_.size(); }
  uint32_t refreshes() const { return refreshes_; }
  uint32_t groupSends() const { return groupSends_; }
  uint32_t keepAlives() const { return keepAlives_; }
  // Drops everything waiting. The values dropped aren't lost: cleared() counts up, and NodeCore
  // then sends every light's value again (A-147: a light whose last step was dropped kept the
  // one before until its value changed).
  void clearQueue();
  uint32_t cleared() const override { return cleared_; }
  // The light may not have its state (another node sent to it): its next value goes out even
  // if it's the one sent last
  void resend(uint16_t id) override;
  // The router: keep-alives may go (no Aputure message is waiting)
  void setKeepAliveOk(bool ok) { keepOk_ = ok; }
  // How long every start has been refused (0 while it works)
  uint32_t failingForMs() const { return failStreak_ ? clock_.millis() - failSince_ : 0; }
  static constexpr uint32_t kMaxRetryGapMs = 1000;
  void resetStats();

  // The last command that went on air for a light (valid if everSent).
  bool lastSent(uint8_t lightId, LightCommand &out) const;

 private:
  // The gap before the next command: a failed start's back-off, else the rush's (busyGapMs) while
  // several lights wait, else gapMs
  uint32_t gapNow() const {
    if (retryGapMs_) return retryGapMs_;
    return rush_ && tun_.busyGapMs ? tun_.busyGapMs : tun_.gapMs;
  }
  enum class State { Idle, Advertising, Gap };

  struct Slot {
    bool pending = false;
    LightCommand cmd;
    uint8_t sendsLeft = 0;
    bool encoded = false;  // adv holds cmd's packet (repeats reuse it, same sequence number;
                           // refreshes and keep-alives get a new one)
    bool firstSendDone = false;
    uint32_t setAtMs = 0;
    uint8_t adv[fastcon::kMaxAdvSize] = {0};
    uint8_t advLen = 0;

    bool refreshing = false;  // the pending send is a refresh
    bool keeping = false;     // ... or a keep-alive
    bool forceNext = false;   // resend(): the next value goes even if it's the same
    uint8_t refreshStage = 0;  // 0 none due, else which refresh is due (1-3)
    uint32_t refreshAtMs = 0;

    bool everSent = false;
    LightCommand lastSent;
    uint32_t lastSendAtMs = 0;
  };

  bool pickNext(uint32_t now, uint8_t &id);
  static constexpr uint32_t kRefreshLateMs = 300;
  static constexpr uint8_t kRefreshEvery = 4;
  bool queueRefresh(uint32_t now, uint32_t lateMs, bool first);
  uint8_t busySlots_ = 0;  // sends that weren't refreshes, since the last refresh or idle slot
  void settled(Slot &s, uint32_t now);
  uint8_t refreshCursor_ = 1;
  bool queueKeepAlive(uint32_t now);
  uint8_t keepCursor_ = 1;
  bool keepOk_ = true;
  void startSend(uint8_t id, uint32_t now);
  void refused(uint32_t now);  // a start failed: wait, longer each time
  uint8_t failStreak_ = 0;
  uint32_t failSince_ = 0, retryGapMs_ = 0;
  uint32_t cleared_ = 0;

  Advertiser &adv_;
  const Clock &clock_;
  fastcon::Encoder encoder_;
  BrMeshTunables tun_;

  // By light ID, for the lights in use only (these were 256 entries each: 18 KB)
  ByLight<Slot> slots_;
  ByLight<WhiteSource> white_{WhiteSource::Auto};
  ByLight<RgbWhite> tint_;
  // Light IDs with a pending value, in service order. A light is in it at most once (its slot's
  // pending flag), so 256 places always do; fixed, so no heap on the radio path (O-09)
  Ring<uint8_t, 256> order_;

  struct RawPacket {
    uint8_t payload[fastcon::kPayloadSize];
  };
  static constexpr size_t kMaxRaw = 32;
  Ring<RawPacket, kMaxRaw> raw_;
  bool rawTurn_ = true;  // alternate raw and light sends when both are waiting
  void startRaw(uint32_t now);
  // One packet for every light, if they all want the same value (groupSend). True if it handled
  // this turn (sent, or the radio refused).
  bool tryGroupSend(uint32_t now);
  uint8_t groupAdv_[fastcon::kMaxAdvSize] = {0};

  State state_ = State::Idle;
  uint32_t stateStartMs_ = 0;
  uint32_t burstMs_ = 0;  // how long the send now on air lasts
  bool rush_ = false;     // a rush of new values: short first sends (busyDurMs)
  bool begun_ = false;
  bool paused_ = false;

  // stats
  uint32_t refreshes_ = 0, keepAlives_ = 0, groupSends_ = 0;
  uint32_t sends_ = 0, valuesSent_ = 0, superseded_ = 0, skipped_ = 0, errors_ = 0, maxDepth_ = 0;
  uint32_t latMin_ = 0, latMax_ = 0;
  uint64_t latSum_ = 0;
};

}  // namespace aether
