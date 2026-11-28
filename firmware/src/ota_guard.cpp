#include "ota_guard.h"

#include <Arduino.h>
#include <Preferences.h>
#include <esp_ota_ops.h>

namespace aether {
namespace ota_guard {

namespace {
const char *kNs = "aether-ota";
bool g_trial = false;
bool g_rolledBack = false;
constexpr uint8_t kMaxTrialBoots = 3;
}  // namespace

void onBoot() {
  Preferences p;
  if (!p.begin(kNs, false)) return;
  g_rolledBack = p.getBool("rolled", false);
  if (!p.getBool("trial", false)) {
    p.end();
    return;
  }
  const uint8_t boots = p.getUChar("boots", 0) + 1;
  if (boots > kMaxTrialBoots) {
    // The new firmware never got healthy: go back to the one before it
    p.putBool("trial", false);
    p.putBool("rolled", true);
    p.end();
    const esp_partition_t *other = esp_ota_get_next_update_partition(nullptr);
    if (other && esp_ota_set_boot_partition(other) == ESP_OK) {
      Serial.println("UPDATE failed to start 3 times: rolling back to the previous firmware");
      delay(100);
      ESP.restart();
    }
    return;
  }
  p.putUChar("boots", boots);  // counted before anything that could crash
  p.end();
  g_trial = true;
}

void loop(uint32_t nowMs, uint32_t healthyMs) {
  if (!g_trial || nowMs < healthyMs) return;
  g_trial = false;
  Preferences p;
  if (!p.begin(kNs, false)) return;
  p.putBool("trial", false);
  p.putUChar("boots", 0);
  p.end();
  Serial.println("UPDATE new firmware is healthy: kept");
}

void startTrial() {
  Preferences p;
  if (!p.begin(kNs, false)) return;
  p.putBool("trial", true);
  p.putUChar("boots", 0);
  p.putBool("rolled", false);
  p.end();
}

bool onTrial() { return g_trial; }
bool rolledBack() { return g_rolledBack; }

}  // namespace ota_guard
}  // namespace aether
