// DMX output: fixtures the node drives over DMX instead of BR Mesh (wired DMX, CRMX, or any
// sACN / Art-Net receiver). Pure C++.
//
// A DMX fixture is a light like any other: it has a light ID, and looks, cues, groups, effects,
// masters and the console all control it the same way, through the same dim, R, G, B, W values.
// Its channel layout says how those values land on its DMX channels.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "output_driver.h"

namespace aether {

// One channel of a fixture's layout
enum class DmxCh : uint8_t {
  Dim,      // intensity
  DimFine,  // low byte of a 16-bit intensity (after a dim channel)
  R,
  G,
  B,
  W,
  Fixed,  // always `value` (e.g. a colour temperature, mode or strobe-off channel)
};
struct DmxChannel {
  DmxCh kind = DmxCh::Dim;
  uint8_t value = 0;  // Fixed only
  bool operator==(const DmxChannel &o) const { return kind == o.kind && value == o.value; }
};
constexpr size_t kMaxDmxChannels = 32;

// Layout text: channels separated by commas or spaces, each one of dim, fine, r, g, b, w, or a
// number 0-255 for a channel held at that value. "dim,r,g,b" is a 4-channel dimmer + RGB light;
// "dim,128,128" an intensity with two fixed channels. 1-32 channels, at least one of dim/r/g/b/w.
bool parseDmxLayout(const std::string &text, std::vector<DmxChannel> &out, std::string &err);
std::string dmxLayoutText(const std::vector<DmxChannel> &layout);

// Fills a fixture's channels from its values. A layout with a dim channel sends the colours as
// they are; one without (plain RGB, say) scales the colours by the intensity instead.
void renderDmx(const std::vector<DmxChannel> &layout, const FixtureValues &v, uint8_t *out);

struct DmxOutFixture {
  uint8_t lightId = 0;
  uint16_t address = 1;  // first channel on the output universe, 1-512
  std::vector<DmxChannel> layout;
};

// The output universe. As an OutputDriver it takes the values of its own lights; the network
// side asks due() each loop and sends slots() when it says so.
class DmxUniverse : public OutputDriver {
 public:
  // Sets the fixtures. Lights that stay keep their values; channels nobody uses go to 0.
  void configure(const std::vector<DmxOutFixture> &fixtures);
  bool handles(uint16_t id) const;
  size_t fixtureCount() const { return fixtures_.size(); }

  bool begin() override { return true; }
  void setFixture(uint16_t id, const FixtureValues &values) override;
  void tick() override {}
  DriverStatus status() const override;

  // A frame should go out: something changed (no more often than every minGapMs), or keepAliveMs
  // since the last one so receivers don't time out. Nothing is sent before a light is first set.
  bool due(uint32_t now, uint32_t minGapMs = 25, uint32_t keepAliveMs = 1000) const;
  void sent(uint32_t now);
  const uint8_t *slots() const { return slots_; }
  uint16_t slotCount() const { return 512; }
  uint32_t frames() const { return frames_; }
  bool active() const { return active_; }

 private:
  struct Entry {
    DmxOutFixture f;
    FixtureValues v;
    bool set = false;
  };
  void render(const Entry &e);
  std::vector<Entry> fixtures_;
  uint8_t slots_[512] = {0};
  bool changed_ = false, active_ = false;
  uint32_t lastSent_ = 0, frames_ = 0, sets_ = 0;
};

// Sends each light to the driver that owns it: DMX fixtures to the DMX universe, everything
// else to BR Mesh.
class RoutingDriver : public OutputDriver {
 public:
  RoutingDriver(OutputDriver &mesh, DmxUniverse &dmx) : mesh_(mesh), dmx_(dmx) {}
  bool begin() override { return mesh_.begin(); }
  void setFixture(uint16_t id, const FixtureValues &v) override {
    if (dmx_.handles(id))
      dmx_.setFixture(id, v);
    else
      mesh_.setFixture(id, v);
  }
  void tick() override { mesh_.tick(); }
  DriverStatus status() const override { return mesh_.status(); }

 private:
  OutputDriver &mesh_;
  DmxUniverse &dmx_;
};

}  // namespace aether
