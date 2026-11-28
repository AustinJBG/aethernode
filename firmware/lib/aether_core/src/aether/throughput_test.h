// Phase 1 throughput tests for the BR Mesh driver. Pure C++.
//
// burst: R rounds of colour changes to N lights. A light's next change is queued only once its
//        previous one has gone on air, so the queue stays full and we measure what the radio can
//        actually push. The last round is always the "check" colour, so you can see at a glance
//        whether every light got the final command.
// ramp:  offered load, like a fade: every light's brightness ramps 1->127 at a fixed update rate.
//        The scheduler drops stale values, and we report how many updates each light really got.
// sweep: runs a burst for each burst-length/gap combination in a grid, pausing between runs so
//        you can check the lights. Each run ends on its own check colour (alternating).
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "brmesh_driver.h"
#include "hal.h"

namespace aether {

struct SweepPoint {
  uint16_t durMs;
  uint16_t gapMs;
};

class ThroughputTest {
 public:
  ThroughputTest(BrMeshDriver &drv, const Clock &clock, LogSink &log) : drv_(drv), clock_(clock), log_(log) {}

  bool startBurst(const std::vector<uint8_t> &ids, uint16_t rounds);
  bool startRamp(const std::vector<uint8_t> &ids, uint32_t durationMs, uint16_t hz);
  bool startSweep(const std::vector<uint8_t> &ids, uint16_t rounds, const std::vector<SweepPoint> &grid,
                  uint32_t pauseMs);
  void tick();
  void abort();
  bool running() const { return mode_ != Mode::None; }

  bool verbose = false;  // log every value as it's queued

  static std::vector<SweepPoint> defaultGrid();

 private:
  enum class Mode { None, Burst, Ramp, Sweep };

  void beginBurstRun(uint8_t checkColour);
  void tickBurst(uint32_t now);
  void tickRamp(uint32_t now);
  void finishRun(const char *kind, uint32_t now);
  LightCommand roundCommand(uint16_t round) const;

  BrMeshDriver &drv_;
  const Clock &clock_;
  LogSink &log_;

  Mode mode_ = Mode::None;
  std::vector<uint8_t> ids_;
  std::vector<uint16_t> queued_;  // per light: rounds queued so far
  uint16_t rounds_ = 0;
  uint32_t startMs_ = 0;
  uint32_t offered_ = 0;
  uint8_t checkColour_ = 0;  // 0 = green, 1 = blue

  // ramp
  uint32_t durationMs_ = 0;
  uint32_t periodMs_ = 0;
  uint32_t nextUpdateMs_ = 0;
  bool rampDone_ = false;

  // sweep
  std::vector<SweepPoint> grid_;
  size_t gridIndex_ = 0;
  uint32_t pauseMs_ = 0;
  uint32_t pauseUntilMs_ = 0;
  bool inPause_ = false;
  bool sweepActive_ = false;
  BrMeshTunables saved_;
};

}  // namespace aether
