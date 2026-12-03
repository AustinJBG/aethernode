// The node's translation core: network packets in (sACN, Art-Net), merge by priority, patch, out
// to the BR Mesh driver. Pure C++: the ESP32 side hands it UDP payloads and ticks it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

#include "artnet.h"
#include "by_light.h"
#include "config.h"
#include "hal.h"
#include "merge.h"
#include "output_driver.h"
#include "patch.h"

namespace aether {

struct InputStats {
  uint32_t sacnPackets = 0;
  uint32_t artnetPackets = 0;
  uint32_t otherUniverse = 0;  // valid packets for a universe this node doesn't use
  uint32_t outOfOrder = 0;     // sACN sequence rule (dropped)
  uint32_t badPackets = 0;
  uint32_t tooBig = 0;         // datagrams longer than the read buffer (dropped)
  uint32_t polls = 0;          // ArtPolls answered
  uint32_t lastPacketMs = 0;   // last packet for our universe
};

class NodeCore {
 public:
  NodeCore(OutputDriver &drv, const Clock &clock) : drv_(drv), clock_(clock), merger_(clock, patch_) {
    merger_.setEffects(&effects_);
  }

  // Rebuilds the patch and input settings. Lights keep their last look.
  void applyConfig(const NodeConfig &cfg);

  // What ArtPollReply says about us
  void setNetInfo(const uint8_t ip[4], const uint8_t mac[6], bool dhcp, const char *name);

  // One UDP payload that arrived on `port`. If it needs an answer (ArtPoll), the reply is written
  // to `reply` and its length returned; otherwise 0.
  size_t onUdp(uint16_t port, const uint8_t *buf, size_t len, const uint8_t srcIp[4], uint8_t *reply,
               size_t replyCap);

  // The datagrams waiting on `sock` (sACN or Art-Net, on `port`), up to kUdpPerPass a call, each to
  // onUdp; an ArtPoll's answer goes back to the sender. `buf` must be bigger than any real packet:
  // one that fills it was longer, and is dropped (cut short, it could read as a different packet).
  // Returns how many it took.
  static constexpr int kUdpPerPass = 16;
  int pollUdp(UdpSocket &sock, uint16_t port, uint8_t *buf, size_t size, uint8_t *reply, size_t replyCap);

  // Merge and send changed lights to the driver. Call every loop.
  void tick();

  // Identify: the light flashes white and off over every input for `ms`. flash=false holds it
  // steady at full white instead: the bulb tests use that to keep the node off the light while
  // they send it raw commands.
  bool identify(uint8_t lightId, uint32_t ms, bool flash = true);
  void stopIdentify();
  void stopIdentify(uint8_t lightId);  // that light's alone

  // Blink test: switch a light between full white and off `hz` times a second for `ms`, over
  // every input, to see how fast the bulb really follows. hz 1-25.
  bool blinkTest(uint8_t lightId, uint8_t hz, uint32_t ms);
  bool blinkTesting() const { return blinkUntil_ != 0; }

  // Park: pin a light at a value over every input until released (SPEC: flagged in the UI)
  bool park(uint8_t lightId, const FixtureValues &v);
  bool unpark(uint8_t lightId);
  void releaseParks();

  // Group submasters: each group (from the config) has a level, 255 = full. A light's output is
  // scaled by every group master it's in, after the merge (like the grand master). Not stored:
  // every group starts at full.
  bool setGroupMaster(uint8_t groupId, uint8_t level);
  uint8_t groupMaster(uint8_t groupId) const;

  // Effects (breathe, chase, ...) over the look
  Effects &effects() { return effects_; }
  uint8_t startEffect(const EffectSpec &spec) { return effects_.start(spec, clock_.millis()); }

  // Cluster (see cluster.h). Every DMX packet for our universe that passed the checks goes to
  // the tap too (a member passes it on to the leader).
  std::function<void(const SourceId &id, SourceKind kind, const char *name, uint8_t priority, const uint8_t *slots,
                     size_t n)>
      inputTap;
  // Console input another node got, merged as if it had arrived here, on our universe
  void injectUniverse(const SourceId &id, SourceKind kind, const char *name, uint8_t priority, const uint8_t *slots,
                      size_t n);
  uint16_t universe() const { return universe_; }
  // Remote: the lights get the values set here (from the cluster's leader), not our own merge
  void setRemote(bool on);
  bool remote() const { return remote_; }
  void setRemoteValue(uint8_t lightId, const FixtureValues &v);
  // Fire a light's one-shot effect again (a look's Go, the Fire button). It goes out on the next
  // tick, after the values: the light's fire count goes up (a cluster's leader sends it) and,
  // if this node sends to the light, its driver fires.
  void fire(uint8_t lightId);
  // Put a light to sleep (Aputure: powered down, after dimming to 0). It goes as a fire does: the
  // count's top bit says it's a sleep.
  // It holds the light at 0 (gliding there at its speed) until a new look for it, and powers it
  // down once it's there.
  void sleep(uint8_t lightId);
  // A lit look recalled or set for it here (Playback::onWake): out of its sleep, or a sleep not yet
  // reached called off, even when the look is the one it was put to sleep at (A-126)
  void wake(uint8_t lightId);
  // Held asleep (sleep(), not yet woken)
  bool asleep(uint8_t lightId) const;
  // Asleep already, from before: a restart (A-77 keeps it) or the last leader (A-71: the light woke
  // when a new leader took over or the node restarted, the console's level still live). It's held
  // at 0 under the first lit look within kSleepLookMs, and wakes when the look changes from that.
  static constexpr uint32_t kSleepLookMs = 10000;
  void holdAsleep(uint8_t lightId);
  // What goes to a light (patch position): its look glided at its speed, then its effects,
  // submaster, grand master and blackout, which act at once. A leader sends these to the members.
  const FixtureValues &output(size_t fixture) const {
    static const FixtureValues none;
    return fixture < out_.size() ? out_[fixture] : none;
  }
  // 0 = never fired; 1-127 counts, bit 7 set when the last was a sleep. A sleep waits for the
  // light to reach 0 (it steps down at its speed); raising it first cancels it.
  uint8_t fireCount(uint8_t lightId) const { return per_[lightId].fireCount; }
  // Member: the leader's fire count for a light (0 = it never fired it). The first one heard is
  // only noted, so joining doesn't fire an old one; a change fires the light (if this node sends
  // to it). The leader's first fire (0, then 1) fires. forgetFires: a new leader, whose counts are its own.
  void setRemoteFire(uint8_t lightId, uint8_t count);
  void forgetFires();
  // Whether this node sends to a light (in a cluster, one node does). A light that starts being
  // sent here gets its value at once.
  void setSends(uint8_t lightId, bool on);
  bool sends(uint8_t lightId) const { return !noSend_[lightId]; }
  // The fastest a light moves, % a second in 1% steps (0 = as set): a fader or fade faster than
  // that is followed at this speed, intensity and colour together (the channel that moves most
  // steps 1% at a time). From its config, or its type's default.
  uint8_t speed(uint8_t lightId) const { return per_[lightId].speed; }

  // Receiving any network data for our universe within the last `withinMs`
  bool receiving(uint32_t withinMs = 3000) const;

  const InputStats &stats() const { return stats_; }
  const Patch &patch() const { return patch_; }
  Merger &merger() { return merger_; }
  const Merger &merger() const { return merger_; }

 private:
  struct SeqTrack {
    uint8_t cid[16];
    uint16_t universe;
    uint8_t last;
    uint32_t lastMs = 0;  // silent past the merge's timeout, any sequence is taken
  };
  void onSacn(const uint8_t *buf, size_t len);
  void onArtDmx(const uint8_t *buf, size_t len, const uint8_t srcIp[4]);
  size_t onArtPoll(uint8_t *reply, size_t cap);

  OutputDriver &drv_;
  const Clock &clock_;
  Patch patch_;
  Merger merger_;
  Effects effects_;
  std::vector<GroupConfig> groups_;
  std::vector<std::pair<uint8_t, uint8_t>> groupLevels_;  // group id, level (only groups not at full)
  void applySubmasters();
  InputStats stats_;
  uint16_t universe_ = 1;
  bool sacnOn_ = true, artnetOn_ = true;
  std::vector<SeqTrack> seq_;

  // Last values pushed to the driver; a fixture is pushed only once something has controlled it,
  // so a reboot with no source doesn't switch every light off
  std::vector<FixtureValues> pushed_;
  std::vector<bool> everPushed_;
  uint32_t cleared_ = 0;  // the driver's cleared() when last seen
  // A light isn't sent anything until a live source has controlled it (after a restart, or when
  // it's new to the patch), except Blackout. The merger moves held values with their light since
  // 0.21.0, so a light already in the patch keeps its own.
  std::vector<bool> waitForSource_;
  std::vector<uint32_t> identifyUntil_;  // 0 = not identifying
  std::vector<uint32_t> identifyStart_;
  std::vector<uint8_t> identifyFlash_;
  size_t blinkFixture_ = 0;
  uint32_t blinkUntil_ = 0, blinkHalfMs_ = 0, blinkStart_ = 0;

  bool remote_ = false;
  ByLight<FixtureValues> remoteV_;  // by light ID, for the lights a leader has sent values for
  LightBits hasRemote_;
  LightBits noSend_;
  // By light ID, for the lights in use (these were four tables of 256 bytes each)
  struct PerLight {
    uint8_t fireCount = 0;  // this node's (leader or alone)
    uint8_t fireSeen = 0;   // member: the leader's, last heard
    uint8_t speed = 0;      // what's sent glides from where it was toward the value, in 1% steps
    uint8_t shown = 0;      // the intensity sent, % (a sleep waits for 0)
  };
  ByLight<PerLight> per_;
  uint32_t fireAsked_[8] = {0}, fireDue_[8] = {0}, fireSeenSet_[8] = {0};  // one bit per light
  uint32_t sleepAsked_[8] = {0}, sleepDue_[8] = {0};  // that one is a sleep
  uint32_t remoteSleep_[8] = {0};  // a member: the leader's last fire for the light was a sleep
  uint32_t sleepWait_[8] = {0};  // to sleep once it's at 0
  struct Pace {
    FixtureValues from, to, mixTo, out;  // the glide's ends (mixTo: to, with from's colour when dark)
    uint8_t k = 0, steps = 0;            // steps done, of
    uint16_t stepMs = 0;                 // when its last step was due (low 16 bits of the clock)
    bool moving = false;
    bool hold = false;                   // asleep: held at 0 until its look changes
    FixtureValues sleepLook;             // the look when it was put to sleep
    uint32_t sleepLookBy = 0;            // holdAsleep: sleepLook is the first lit look before this
  };
  std::vector<Pace> pace_;
  std::vector<FixtureValues> out_;  // per patch position: what goes to the light
  FixtureValues paced(uint8_t lightId, size_t i, const FixtureValues &v, uint32_t now);
  void push(uint8_t lightId, size_t i, const FixtureValues &v, uint32_t now);
  bool fireAny_ = false;

  artnet::NodeInfo info_{};
  char shortName_[18] = "aethernode";
  char longName_[64] = "AetherNode";
};

}  // namespace aether
