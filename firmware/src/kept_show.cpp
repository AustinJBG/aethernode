#include "kept_show.h"

#include <Arduino.h>
#include <esp_attr.h>
#include <esp_system.h>

#include "aether/cluster.h"
#include "aether/restart_keep.h"
#include "aether/version.h"
#include "diag.h"

using namespace aether;

namespace kept_show {
namespace {

// Not cleared at start-up: what the last run wrote is still here after a software reset, a panic
// or a watchdog (a power cut leaves noise, which the check refuses)
__NOINIT_ATTR uint8_t g_buf[keep::kMaxBytes];
bool g_off = false;
uint32_t g_at = 0;

uint32_t firmware() { return cluster::hash(AETHER_FW_LABEL); }

}  // namespace

size_t restore(Playback &pb, NodeCore &node, const NodeConfig &cfg, uint8_t &master, bool &blackout) {
  const int why = diag::resetCode();
  const bool kept = cfg.clusterName.empty() && (diag::crashed() || why == ESP_RST_SW);
  keep::Snapshot s;
  const bool ok = kept && keep::decode(g_buf, sizeof(g_buf), firmware(), s);
  keep::forget(g_buf, sizeof(g_buf));  // (once: if putting it back crashes, the next start is clean)
  if (!ok) return 0;
  master = s.carry.state.master;
  blackout = s.carry.state.blackout;
  const size_t n = keep::restore(s, millis(), pb, node);
  return n ? n : 1;  // (something came back: the masters, the schedule's place)
}

void loop(uint32_t now, const Playback &pb, NodeCore &node, const NodeConfig &cfg) {
  if (g_off || now - g_at < 1000) return;
  g_at = now;
  if (!cfg.clusterName.empty() || !keep::save(pb, node, cfg, firmware(), g_buf, sizeof(g_buf)))
    keep::forget(g_buf, sizeof(g_buf));
}

void forget() {
  g_off = true;
  keep::forget(g_buf, sizeof(g_buf));
}

}  // namespace kept_show
