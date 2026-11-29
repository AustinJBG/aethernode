// Aputure lights (Sidus Mesh). Pure C++: the light commands, how a light's dim/R/G/B/W values
// become them, and the output driver that schedules them on air. The mesh encryption lives on
// the ESP32 side (src/sidus_mesh.cpp) behind SidusEncoder.
//
// Sidus lights are Bluetooth SIG Mesh nodes. They take a vendor message, opcode 0x26, with a
// 10-byte payload: p[0] is the sum of p[1..9], p[9] the command, the rest a bit field (bit k is
// bit k%8 of p[k/8]). Proven on an MC Pro.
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

// What an Aputure light shows for these values. Returns false for off (dim 0, or nothing lit).
// White goes out as CCT: W alone (its level is W), or equal R, G and B (plus W). Its colour
// temperature and tint are the values' ct and gm, or `kelvin` and none where they're 0. A colour
// goes out as HSI, with W paling it. rgbOnly: always HSI.
// Like any RGBW light, dim with no colour and no white is dark (0.15 and before: full white).
bool render(const FixtureValues &v, uint16_t kelvin, bool rgbOnly, uint8_t out[kPayload]);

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
};

struct SidusTunables {
  uint16_t airMs = 60;       // each message is on air this long (about 3 advertising events)
  uint8_t copies = 2;        // each new state goes out this many times (fresh sequence numbers)
  uint16_t refreshMs = 1500; // and once more this long after it settles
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

  bool onAir() const { return onAir_; }
  bool wants() const;  // a message is waiting
  bool startNext();    // puts the next message on air; false if none (or it couldn't)

  SidusTunables &tunables() { return tun_; }

 private:
  enum class Item : uint8_t { None, Off, On, State };
  struct Light {
    SidusLight cfg;
    bool wantOn = false, set = false;
    FixtureValues vals;  // the last values set, to re-render on a settings change
    uint8_t want[sidus::kPayload] = {0};
    int8_t power = -1;  // last sent: -1 unknown, 0 off, 1 on
    bool haveState = false;
    uint8_t have[sidus::kPayload] = {0};
    Item last = Item::None;
    uint8_t copiesLeft = 0;
    bool refreshDue = false;
    uint32_t lastSendMs = 0;
  };
  Light *find(uint16_t id);
  const Light *find(uint16_t id) const;
  Item next(const Light &l) const;
  bool due(const Light &l, uint32_t now) const;

  Advertiser &adv_;
  const Clock &clock_;
  SidusEncoder &enc_;
  SidusTunables tun_;
  std::vector<Light> lights_;
  size_t cursor_ = 0;
  bool onAir_ = false;
  uint32_t airStart_ = 0;
  uint32_t sends_ = 0, values_ = 0, errors_ = 0;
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

 private:
  BrMeshDriver &mesh_;
  SidusDriver &sidus_;
  bool sidusTurn_ = false;
};

}  // namespace aether
