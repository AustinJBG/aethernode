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
// refresh1Ms and then refresh2Ms after its last send. Refreshes use the air time nothing else
// wants: they go out when no new value is waiting. One exception: while other lights keep
// changing (an effect, a chase) there is always a new value waiting, and a refresh would wait for
// as long as the effect ran, so a bulb that missed its cue to black stayed lit. A refresh that is
// kRefreshLateMs overdue takes one slot in kRefreshEvery, once every light now waiting has been
// sent to since it came due. It never goes ahead of a value that hasn't had its turn.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>

#include "by_light.h"
#include "channel_map.h"
#include "fastcon_codec.h"
#include "hal.h"
#include "light_command.h"
#include "output_driver.h"

namespace aether {

struct BrMeshTunables {
  uint16_t advDurationMs = 50;        // "burst length": how long each command is advertised
  uint16_t gapMs = 10;                // gap between commands
  uint16_t advIntervalMin = 0x20;     // 0.625 ms units
  uint16_t advIntervalMax = 0x40;
  uint8_t repeat = 1;                 // transmissions per value (1-5)
  uint16_t refresh1Ms = 0;            // resend a settled value this long after its last send (0 = off)
  uint16_t refresh2Ms = 0;            // and again this long after that (0 = off)
  uint16_t perLightMinIntervalMs = 0; // min time between transmissions to the same light
  fastcon::AdvLength advLength = fastcon::AdvLength::Esphome;  // AD length byte, see protocol-notes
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
  void clearQueue();
  void resetStats();

  // The last command that went on air for a light (valid if everSent).
  bool lastSent(uint8_t lightId, LightCommand &out) const;

 private:
  enum class State { Idle, Advertising, Gap };

  struct Slot {
    bool pending = false;
    LightCommand cmd;
    uint8_t sendsLeft = 0;
    bool encoded = false;  // adv holds cmd's packet (repeats reuse it, same sequence number)
    bool firstSendDone = false;
    uint32_t setAtMs = 0;
    uint8_t adv[fastcon::kMaxAdvSize] = {0};
    uint8_t advLen = 0;

    bool refreshing = false;  // the pending send is a refresh
    uint8_t refreshStage = 0;  // 0 none due, 1 first refresh due, 2 second due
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
  void startSend(uint8_t id, uint32_t now);

  Advertiser &adv_;
  const Clock &clock_;
  fastcon::Encoder encoder_;
  BrMeshTunables tun_;

  // By light ID, for the lights in use only (these were 256 entries each: 18 KB)
  ByLight<Slot> slots_;
  ByLight<WhiteSource> white_{WhiteSource::Auto};
  ByLight<RgbWhite> tint_;
  std::deque<uint8_t> order_;  // light IDs with a pending value, in service order

  struct RawPacket {
    uint8_t payload[fastcon::kPayloadSize];
  };
  static constexpr size_t kMaxRaw = 32;
  std::deque<RawPacket> raw_;
  bool rawTurn_ = true;  // alternate raw and light sends when both are waiting
  void startRaw(uint32_t now);

  State state_ = State::Idle;
  uint32_t stateStartMs_ = 0;
  bool begun_ = false;
  bool paused_ = false;

  // stats
  uint32_t refreshes_ = 0;
  uint32_t sends_ = 0, valuesSent_ = 0, superseded_ = 0, skipped_ = 0, errors_ = 0, maxDepth_ = 0;
  uint32_t latMin_ = 0, latMax_ = 0;
  uint64_t latSum_ = 0;
};

}  // namespace aether
