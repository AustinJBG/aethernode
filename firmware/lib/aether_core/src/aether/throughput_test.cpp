#include "throughput_test.h"

namespace aether {

static const char *checkName(uint8_t c) { return c == 0 ? "GREEN" : "BLUE"; }

std::vector<SweepPoint> ThroughputTest::defaultGrid() {
  // Burst length x gap, from the slowest (most reliable) to the fastest.
  return {{100, 10}, {50, 10}, {50, 2}, {35, 2}, {25, 2}, {20, 2}};
}

LightCommand ThroughputTest::roundCommand(uint16_t round) const {
  if (round + 1 == rounds_) {
    return checkColour_ == 0 ? LightCommand::color(127, 0, 255, 0) : LightCommand::color(127, 0, 0, 255);
  }
  // Alternate red and magenta, neither of which looks like a check colour
  return (round % 2 == 0) ? LightCommand::color(127, 255, 0, 0) : LightCommand::color(127, 255, 0, 255);
}

bool ThroughputTest::startBurst(const std::vector<uint8_t> &ids, uint16_t rounds) {
  if (running() || ids.empty() || rounds == 0) return false;
  ids_ = ids;
  rounds_ = rounds;
  mode_ = Mode::Burst;
  sweepActive_ = false;
  beginBurstRun(0);
  return true;
}

void ThroughputTest::beginBurstRun(uint8_t checkColour) {
  checkColour_ = checkColour;
  queued_.assign(ids_.size(), 0);
  offered_ = 0;
  drv_.clearQueue();
  drv_.resetStats();
  startMs_ = clock_.millis();
  const BrMeshTunables &t = drv_.tunables();
  log_.printf("TEST burst: %u lights x %u rounds, dur=%u gap=%u int=0x%02x-0x%02x repeat=%u minint=%u; "
              "expect every light %s at the end\n",
              (unsigned)ids_.size(), (unsigned)rounds_, t.advDurationMs, t.gapMs, t.advIntervalMin,
              t.advIntervalMax, t.repeat, t.perLightMinIntervalMs, checkName(checkColour));
}

bool ThroughputTest::startRamp(const std::vector<uint8_t> &ids, uint32_t durationMs, uint16_t hz) {
  if (running() || ids.empty() || durationMs == 0 || hz == 0) return false;
  ids_ = ids;
  durationMs_ = durationMs;
  periodMs_ = 1000u / hz;
  if (periodMs_ == 0) periodMs_ = 1;
  offered_ = 0;
  rampDone_ = false;
  drv_.clearQueue();
  drv_.resetStats();
  startMs_ = clock_.millis();
  nextUpdateMs_ = startMs_;
  mode_ = Mode::Ramp;
  log_.printf("TEST ramp: %u lights, %lu ms, %u Hz offered per light\n", (unsigned)ids_.size(),
              (unsigned long)durationMs, hz);
  return true;
}

bool ThroughputTest::startSweep(const std::vector<uint8_t> &ids, uint16_t rounds, const std::vector<SweepPoint> &grid,
                                uint32_t pauseMs) {
  if (running() || ids.empty() || rounds == 0 || grid.empty()) return false;
  ids_ = ids;
  rounds_ = rounds;
  grid_ = grid;
  gridIndex_ = 0;
  pauseMs_ = pauseMs;
  inPause_ = false;
  sweepActive_ = true;
  saved_ = drv_.tunables();
  mode_ = Mode::Sweep;
  log_.printf("TEST sweep: %u runs, %lu ms pause between runs to check the lights\n", (unsigned)grid_.size(),
              (unsigned long)pauseMs);
  drv_.tunables().advDurationMs = grid_[0].durMs;
  drv_.tunables().gapMs = grid_[0].gapMs;
  log_.printf("SWEEP run 1/%u\n", (unsigned)grid_.size());
  beginBurstRun(0);
  return true;
}

void ThroughputTest::abort() {
  if (!running()) return;
  drv_.clearQueue();
  if (sweepActive_) drv_.tunables() = saved_;
  sweepActive_ = false;
  mode_ = Mode::None;
  log_.write("TEST aborted\n");
}

void ThroughputTest::tick() {
  const uint32_t now = clock_.millis();
  switch (mode_) {
    case Mode::None: return;
    case Mode::Burst: tickBurst(now); return;
    case Mode::Ramp: tickRamp(now); return;
    case Mode::Sweep:
      if (inPause_) {
        if (static_cast<int32_t>(now - pauseUntilMs_) < 0) return;
        inPause_ = false;
        gridIndex_++;
        if (gridIndex_ >= grid_.size()) {
          drv_.tunables() = saved_;
          sweepActive_ = false;
          mode_ = Mode::None;
          log_.write("SWEEP done, tunables restored. Note which runs left any light on the wrong colour.\n");
          return;
        }
        drv_.tunables().advDurationMs = grid_[gridIndex_].durMs;
        drv_.tunables().gapMs = grid_[gridIndex_].gapMs;
        log_.printf("SWEEP run %u/%u\n", (unsigned)(gridIndex_ + 1), (unsigned)grid_.size());
        beginBurstRun(static_cast<uint8_t>(gridIndex_ % 2));
        return;
      }
      tickBurst(now);
      return;
  }
}

void ThroughputTest::tickBurst(uint32_t now) {
  bool allQueued = true;
  for (size_t i = 0; i < ids_.size(); i++) {
    if (queued_[i] >= rounds_) continue;
    allQueued = false;
    if (drv_.isPending(ids_[i])) continue;
    drv_.send(ids_[i], roundCommand(queued_[i]), true);
    if (verbose) log_.printf("  t=%lu light %u round %u\n", (unsigned long)(now - startMs_), ids_[i], queued_[i]);
    queued_[i]++;
    offered_++;
  }
  if (allQueued && drv_.idle()) {
    finishRun("burst", now);
    if (mode_ == Mode::Sweep) {
      inPause_ = true;
      pauseUntilMs_ = now + pauseMs_;
      log_.printf("SWEEP check now: every light should be %s (next run in %lu ms)\n", checkName(checkColour_),
                  (unsigned long)pauseMs_);
    } else {
      mode_ = Mode::None;
    }
  }
}

void ThroughputTest::tickRamp(uint32_t now) {
  const uint32_t elapsed = now - startMs_;
  if (!rampDone_ && static_cast<int32_t>(now - nextUpdateMs_) >= 0) {
    nextUpdateMs_ += periodMs_;
    const bool last = elapsed >= durationMs_;
    const uint32_t e = last ? durationMs_ : elapsed;
    const uint8_t bri = static_cast<uint8_t>(1 + (126u * e) / durationMs_);
    for (uint8_t id : ids_) {
      drv_.send(id, LightCommand::on(bri), false);
      offered_++;
    }
    if (last) rampDone_ = true;
  }
  if (rampDone_ && drv_.idle()) {
    finishRun("ramp", now);
    mode_ = Mode::None;
  }
}

void ThroughputTest::finishRun(const char *kind, uint32_t now) {
  const DriverStatus st = drv_.status();
  const BrMeshTunables &t = drv_.tunables();
  const uint32_t ms = now - startMs_;
  const double secs = ms > 0 ? ms / 1000.0 : 0.001;
  const double sendsPerS = st.sends / secs;
  const double valuesPerS = st.valuesSent / secs;
  const double perLightHz = ids_.empty() ? 0 : valuesPerS / ids_.size();
  // One CSV line per run, easy to paste into docs/phase1-results.md
  log_.printf(
      "RESULT,%s,lights=%u,offered=%lu,values=%lu,sends=%lu,superseded=%lu,errors=%lu,ms=%lu,"
      "sends_per_s=%.1f,values_per_s=%.1f,per_light_hz=%.2f,lat_min=%lu,lat_avg=%lu,lat_max=%lu,"
      "dur=%u,gap=%u,imin=0x%02x,imax=0x%02x,repeat=%u,minint=%u\n",
      kind, (unsigned)ids_.size(), (unsigned long)offered_, (unsigned long)st.valuesSent, (unsigned long)st.sends,
      (unsigned long)st.superseded, (unsigned long)st.errors, (unsigned long)ms, sendsPerS, valuesPerS, perLightHz,
      (unsigned long)st.latencyMinMs, (unsigned long)st.latencyAvgMs, (unsigned long)st.latencyMaxMs, t.advDurationMs,
      t.gapMs, t.advIntervalMin, t.advIntervalMax, t.repeat, t.perLightMinIntervalMs);
}

}  // namespace aether
