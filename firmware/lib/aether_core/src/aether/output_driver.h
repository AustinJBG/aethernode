// Output driver interface: one driver per light protocol. Pure C++.
#pragma once

#include <cstdint>

namespace aether {

// One fixture's channels, DMX-style (0..255 each). BR Mesh uses the 5-channel profile.
struct FixtureValues {
  uint8_t dim = 0;
  uint8_t r = 0, g = 0, b = 0, w = 0;
};

struct DriverStatus {
  const char *name = "";
  bool ready = false;
  uint32_t sends = 0;           // transmissions put on air, including repeats
  uint32_t valuesSent = 0;      // distinct values sent (first transmission of each)
  uint32_t superseded = 0;      // queued values replaced by a newer one before they were sent
  uint32_t skippedUnchanged = 0;
  uint32_t errors = 0;
  uint32_t queueDepth = 0;
  uint32_t maxQueueDepth = 0;
  uint32_t latencyMinMs = 0;    // value set -> first transmission starts
  uint32_t latencyMaxMs = 0;
  uint32_t latencyAvgMs = 0;
};

class OutputDriver {
 public:
  virtual ~OutputDriver() = default;
  virtual bool begin() = 0;
  virtual void setFixture(uint16_t id, const FixtureValues &values) = 0;
  virtual void tick() = 0;  // sends queued changes; call every loop
  virtual DriverStatus status() const = 0;
};

}  // namespace aether
