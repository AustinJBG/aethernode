// Aputure lights (Sidus Mesh). Pure C++: the light commands, how a light's dim/R/G/B/W values
// become them, and the output driver that schedules them on air. The mesh encryption lives on
// the ESP32 side (src/sidus_mesh.cpp) behind SidusEncoder.
//
// Sidus lights are Bluetooth SIG Mesh nodes. They take a vendor message, opcode 0x26, with a
// 10-byte payload: p[0] is the sum of p[1..9], p[9] the command, the rest a bit field (bit k is
// bit k%8 of p[k/8]). Proven on an MC Pro. Native RGB and the built-in effects
// follow Sidus Link's own packing as published by neyako/amaran-hacs (MIT) and OpenClapper
// (Apache-2.0), whose test vectors the unit tests check against.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "brmesh_driver.h"
#include "hal.h"
#include "output_driver.h"

namespace aether {
namespace sidus {

constexpr size_t kPayload = 10;
constexpr uint8_t kOpcode = 0x26;

// Intensity v is 0-1000 (tenths of a percent) everywhere.
void intensity(uint8_t out[kPayload], uint16_t v);
void cct(uint8_t out[kPayload], uint16_t kelvin, uint16_t v, int gm = 0);  // gm -10..10
void hsi(uint8_t out[kPayload], uint16_t hue, uint8_t sat, uint16_t v);   // hue 0-360, sat 0-100
void power(uint8_t out[kPayload], bool on);

// Battery: a getter the light answers with its charge, the minutes it has left, its battery's
// voltage and the cable's (0 = on battery). It doesn't say whether it's charging.
struct Battery {
  uint8_t pct = 0;
  uint16_t minutes = 0;  // its own estimate
  uint16_t mv = 0;       // battery, mV
  uint16_t extMv = 0;    // cable power, mV (0 = none)
  bool cable() const { return extMv > 0; }
};
void batteryAsk(uint8_t out[kPayload]);
bool parseBattery(const uint8_t p[kPayload], Battery &out);  // false if it isn't one
// Native RGB: each channel 0-1000, intensity v
void rgb(uint8_t out[kPayload], uint16_t r, uint16_t g, uint16_t b, uint16_t v);

// Built-in effects (the first generation, which the MC has): code 0-14, as named here
constexpr uint8_t kEffects = 15;
const char *effectName(uint8_t code);  // "" past the end
// The highest frequency step an effect takes (10 or 11; 11 is random on some)
uint8_t effectMaxFrequency(uint8_t code);
// What an effect is lit with, for the effects that take it: white at kelvin, or a colour for
// Faulty bulb and Pulsing. The other effects' settings are Sidus Link's defaults.
struct EffectLook {
  uint16_t kelvin = 5600;
  bool colour = false;
  uint16_t hue = 0;
  uint8_t sat = 100;
};
// Runs effect `code` at intensity v and frequency step freq (0 = Sidus Link's default, 5)
void effect(uint8_t out[kPayload], uint8_t code, uint16_t v, uint8_t freq, const EffectLook &look);
// Stops the running effect: the light goes back to plain white
void effectOff(uint8_t out[kPayload]);

// What an Aputure light shows for these values. Returns false for off (dim 0, or nothing lit).
// White goes out as CCT: W alone (its level is W), or equal R, G and B (plus W). Its colour
// temperature and tint are the values' ct and gm, or `kelvin` and none where they're 0. A colour
// goes out as HSI, with W paling it. rgbOnly: always HSI.
// Like any RGBW light, dim with no colour and no white is dark (0.15 and before: full white).
// rgb: colours as native RGB instead of HSI (white stays CCT). An effect (v.fx) runs at dim, with
// the colour or the white temperature where the effect takes one.
bool render(const FixtureValues &v, uint16_t kelvin, bool rgbOnly, uint8_t out[kPayload], bool rgb = false);

}  // namespace sidus

// Turns a light command into one advertisement (the mesh network PDU, encrypted). Returns the
// advertising data length, or 0 if it can't (no keys).
class SidusEncoder {
 public:
  virtual ~SidusEncoder() = default;
  virtual size_t encode(uint16_t dst, const uint8_t payload[sidus::kPayload], uint8_t adv[31]) = 0;
};

struct SidusLight {
  uint8_t lightId = 0;
  uint16_t addr = 0;  // the light's unicast address
  uint16_t kelvin = 5600;
  bool rgbOnly = false;
  bool rgb = false;    // colours as native RGB (else HSI)
};

struct SidusTunables {
  uint16_t airMs = 60;       // each message is on air this long (about 3 advertising events)
  uint8_t copies = 2;        // each new state goes out this many times (fresh sequence numbers)
  uint16_t refreshMs = 1500; // and once more this long after it settles
  uint16_t retryMs = 250;    // after a message couldn't go out: wait this long (the radio is the bulbs')
  uint16_t copyGapMs = 100;  // a state's copy waits this long: a newer state (a fade's next step) goes instead
  // Idle (O-19): a settled light's state again this often, in turn, when nothing else wants the
  // radio, so a light switched off and on (a battery swap) or that missed every copy comes back
  // to the look. Not an effect: sent again, it would start over. 0 = off.
  uint16_t keepAliveMs = 0;
};

// What the Aputure side did, for the status page
struct SidusStats {
  uint32_t sends = 0;        // messages put on air
  uint32_t encodeFails = 0;  // couldn't build one (no Sidus keys loaded)
  uint32_t radioFails = 0;   // the radio didn't take one
  uint32_t keepAlives = 0;   // idle re-sends (keepAliveMs)
};

// Schedules the lights' commands: newest state wins, lights served in turn, one message on air
// at a time. It doesn't take the radio by itself: the router starts each message (startNext) so
// it can take turns with BR Mesh.
class SidusDriver : public OutputDriver {
 public:
  SidusDriver(Advertiser &adv, const Clock &clock, SidusEncoder &enc) : adv_(adv), clock_(clock), enc_(enc) {}

  // Sets the lights. Lights that stay keep their state; new ones start unknown (power is sent).
  void configure(const std::vector<SidusLight> &lights);
  bool handles(uint16_t id) const { return find(id) != nullptr; }
  size_t lightCount() const { return lights_.size(); }

  bool begin() override { return true; }
  void setFixture(uint16_t id, const FixtureValues &v) override;
  void tick() override;  // ends a message's air time
  DriverStatus status() const override;
  void fire(uint16_t id) override;  // its effect again (twice, as a new state), if it's on one
  void sleep(uint16_t id) override; // dark, then powered down; a new level wakes it
  void resend(uint16_t id) override; // power and state go again, whatever was sent before

  bool onAir() const { return onAir_; }
  bool wants() const;  // a message is waiting
  bool startNext();    // puts the next message on air; false if none (or it couldn't)
  // Puts the next keep-alive on air (the router calls it only when nothing else is waiting)
  bool startKeepAlive();

  SidusTunables &tunables() { return tun_; }
  SidusStats stats() const { return SidusStats{sends_, encodeFails_, radioFails_, keepAlives_}; }

 private:
  enum class Item : uint8_t { None, Off, On, FxStop, State };
  struct Light {
    SidusLight cfg;
    bool set = false;
    // At 0 the light stays on, dark (waking from off it jumps): it's only powered down asleep
    bool asleep = false;
    FixtureValues vals;  // the last values set, to re-render on a settings change
    uint8_t want[sidus::kPayload] = {0};
    int8_t power = -1;  // last sent: -1 unknown, 0 off, 1 on
    bool haveState = false;
    uint8_t have[sidus::kPayload] = {0};
    bool fxHave = false;     // the last state sent was an effect: stop it before plain light
    Item last = Item::None;
    uint8_t copiesLeft = 0;
    bool refreshDue = false;
    uint32_t lastSendMs = 0;
  };
  Light *find(uint16_t id);
  const Light *find(uint16_t id) const;
  Item next(const Light &l) const;
  bool due(const Light &l, uint32_t now) const;
  bool keepDue(const Light &l, uint32_t now) const;
  bool put(Light &l, const uint8_t p[sidus::kPayload], uint32_t now);  // on air, or held after a failure
  size_t keepCursor_ = 0;
  uint32_t keepAlives_ = 0;
  void show(Light &l);  // its state from its values (dark, still on, at 0)

  Advertiser &adv_;
  const Clock &clock_;
  SidusEncoder &enc_;
  SidusTunables tun_;
  std::vector<Light> lights_;
  size_t cursor_ = 0;
  bool onAir_ = false;
  uint32_t airStart_ = 0;
  uint32_t sends_ = 0, values_ = 0, errors_ = 0, encodeFails_ = 0, radioFails_ = 0;
  // After a failed message nothing is due until then, so a light that can't be sent to
  // doesn't hold the radio from the bulbs (it once held it for good)
  bool holding_ = false;
  uint32_t holdStart_ = 0;
};

// Sends each light to its driver (Aputure lights to Sidus, the rest to BR Mesh) and shares the
// one radio between them: they take turns, so neither starves the other.
class RoutingDriver : public OutputDriver {
 public:
  RoutingDriver(BrMeshDriver &mesh, SidusDriver &sidus) : mesh_(mesh), sidus_(sidus) {}
  bool begin() override { return mesh_.begin(); }
  void setFixture(uint16_t id, const FixtureValues &v) override {
    if (sidus_.handles(id))
      sidus_.setFixture(id, v);
    else
      mesh_.setFixture(id, v);
  }
  void tick() override;
  DriverStatus status() const override { return mesh_.status(); }
  void fire(uint16_t id) override {
    if (sidus_.handles(id)) sidus_.fire(id);
  }
  void sleep(uint16_t id) override {
    if (sidus_.handles(id)) sidus_.sleep(id);
  }
  void resend(uint16_t id) override {
    if (sidus_.handles(id)) sidus_.resend(id);
    else mesh_.resend(id);
  }
  uint32_t cleared() const override { return mesh_.cleared(); }
  const SidusDriver &sidus() const { return sidus_; }

 private:
  BrMeshDriver &mesh_;
  SidusDriver &sidus_;
  bool sidusTurn_ = false;
};

// The radio's hand-off between the light drivers (run by the main loop) and a Sidus job (pairing,
// a battery read, a scan: run by its own task). The job asks and waits to be granted; the loop
// grants on its next pass; the job says when it's done. A job that gave up waiting, or whose first
// radio command failed, used to leave "wanted" set for good: the loop then never ran the light
// drivers again and every light, bulbs included, stopped until the node restarted.
class AirHandoff {
 public:
  // Job: ask for the radio. A grant left over from before doesn't count.
  void ask() {
    have_ = false;
    want_ = true;
  }
  bool granted() const { return have_; }
  bool wanted() const { return want_; }
  // Job: finished with it, or gave up. The light drivers have the radio again.
  void done() {
    want_ = false;  // first: the loop mustn't grant it again in between
    have_ = false;
  }
  // Loop, every pass: hands the radio over when it's asked for (stopLights() is called once, for
  // whatever the light drivers had on air). True when the light drivers may send.
  template <typename StopLights>
  bool loop(StopLights stopLights) {
    if (want_ && !have_) {
      stopLights();
      have_ = true;
    } else if (!want_ && have_) {
      have_ = false;
    }
    return !want_;
  }

 private:
  volatile bool want_ = false, have_ = false;
};

// A Sidus (Bluetooth Mesh) message carries a 24-bit sequence number, and a light drops anything
// from a sender whose number doesn't go up. After 16,777,216 messages from one address there are
// none left (12.9 days of sending at 15 a second): the node then moves to an address it has never
// sent from, where the count starts again. True when it's time to (a little before the last one).
constexpr uint32_t kSidusSeqLimit = 0x1000000;
inline bool sidusSeqSpent(uint32_t next) { return next >= kSidusSeqLimit - 256; }

// The mark a board keeps of what its sequence count belongs to: the network key and its own
// address. 0 with no keys.
inline uint32_t sidusFingerprint(bool haveKeys, const uint8_t netKey[16], uint16_t addr) {
  if (!haveKeys) return 0;
  uint32_t h = 2166136261u;
  for (int i = 0; i < 16; i++) h = (h ^ netKey[i]) * 16777619u;
  h = (h ^ (addr & 0xFF)) * 16777619u;
  h = (h ^ (addr >> 8)) * 16777619u;
  return h | 1;
}
// What a board does about its sender address when its keys are set: `known`/`stored`, the mark it
// kept; `now`, the mark of the settings it has been given.
enum class SidusAddr : uint8_t {
  Own,          // the same keys and address as before: the count carries on
  RecordAsOwn,  // no mark yet (a board from before 0.19.18, or its first start): these are its own
  Forget,       // the keys are gone
  Move,         // keys or an address from elsewhere (a backup, the cluster): it takes a fresh address
};
inline SidusAddr sidusAddrState(bool known, uint32_t stored, uint32_t now) {
  if (!known) return SidusAddr::RecordAsOwn;
  if (now == stored) return SidusAddr::Own;
  return now ? SidusAddr::Move : SidusAddr::Forget;
}

// The sender addresses (1-255) one board has sent from with one network key. Kept on the board
// itself, beside its sequence count, as well as in the settings' list (NodeConfig::sidusUsed):
// restoring a backup replaces the settings, and with them that list, so a node could be sent back
// to an address the lights had already heard it count on, starting from 1.
struct SidusSent {
  uint8_t bits[32] = {0};
  void add(uint16_t a) {
    if (a >= 1 && a <= 255) bits[a >> 3] |= static_cast<uint8_t>(1 << (a & 7));
  }
  bool has(uint16_t a) const { return a >= 1 && a <= 255 && ((bits[a >> 3] >> (a & 7)) & 1); }
  void clear() {
    for (uint8_t &b : bits) b = 0;
  }
  void addTo(std::vector<uint16_t> &out) const {
    for (uint16_t a = 1; a <= 255; a++)
      if (has(a)) out.push_back(a);
  }
};

// "sidus scan [seconds]": how long to listen, in ms. 10 s with no number, otherwise 1-30 s: the
// scan has the radio, so no light gets anything until it ends (an unbounded one stopped a node's
// output for days).
inline uint32_t sidusScanMs(bool given, int seconds) {
  if (!given) return 10000;
  return static_cast<uint32_t>(seconds < 1 ? 1 : seconds > 30 ? 30 : seconds) * 1000;
}

}  // namespace aether
