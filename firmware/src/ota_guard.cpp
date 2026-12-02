#include "ota_guard.h"

#include <Arduino.h>
#include <Preferences.h>
#include <esp_ota_ops.h>

#include "aether/ota_trial.h"

namespace aether {
namespace ota_guard {

namespace {
const char *kNs = "aether-ota";
bool g_trial = false;
bool g_rolledBack = false;

bool read(Preferences &p, ota_trial::Stored &s) {
  if (!p.begin(kNs, false)) return false;
  s.trial = p.getBool("trial", false);
  s.boots = p.getUChar("boots", 0);
  s.slot = p.isKey("slot") ? p.getString("slot", "").c_str() : "";  // (older firmware wrote none)
  s.rolled = p.getBool("rolled", false);
  return true;
}

void write(Preferences &p, const ota_trial::Stored &s) {
  p.putBool("trial", s.trial);
  p.putUChar("boots", s.boots);
  p.putString("slot", s.slot.c_str());
  p.putBool("rolled", s.rolled);
}

std::string runningSlot() {
  const esp_partition_t *r = esp_ota_get_running_partition();
  return r ? r->label : "";
}
}  // namespace

void onBoot() {
  Preferences p;
  ota_trial::Stored s;
  if (!read(p, s)) return;
  g_rolledBack = s.rolled;
  switch (ota_trial::onBoot(s, runningSlot())) {
    case ota_trial::Boot::Normal:
      break;
    case ota_trial::Boot::Stale:
      write(p, s);
      Serial.println("UPDATE the trial was for firmware that never started: dropped");
      break;
    case ota_trial::Boot::OnTrial:
      write(p, s);  // counted before anything that could crash
      g_trial = true;
      break;
    case ota_trial::Boot::RollBack: {
      // The new firmware never got healthy: go back to the one before it. Only a switch that
      // worked is recorded as a rollback (it used to be recorded first, so a failed switch left
      // the bad firmware running, off trial, reporting that it had been undone).
      const esp_partition_t *other = esp_ota_get_next_update_partition(nullptr);
      const bool switched = other && esp_ota_set_boot_partition(other) == ESP_OK;
      ota_trial::afterRollBack(s, switched);
      write(p, s);
      p.end();
      if (switched) {
        Serial.println("UPDATE failed to start 3 times: rolling back to the previous firmware");
        delay(100);
        ESP.restart();
      }
      Serial.println("WARN UPDATE failed to start 3 times, and the previous firmware can't be started: keeping this one");
      return;
    }
  }
  p.end();
}

void loop(uint32_t nowMs, bool reachable, uint32_t giveUpMs) {
  if (!g_trial) return;
  switch (ota_trial::check(nowMs, reachable, giveUpMs)) {
    case ota_trial::Verdict::Wait:
      return;
    case ota_trial::Verdict::Keep: {
      g_trial = false;
      clearTrial();
      Serial.println("UPDATE new firmware is healthy: kept");
      return;
    }
    case ota_trial::Verdict::Fail:
      Serial.printf("UPDATE new firmware isn't on the network after %u minutes: restarting (a failed boot of its trial)\n",
                    (unsigned)(giveUpMs / 60000));
      delay(100);
      ESP.restart();
  }
}

void startTrial() {
  Preferences p;
  if (!p.begin(kNs, false)) return;
  const esp_partition_t *next = esp_ota_get_next_update_partition(nullptr);  // the slot Update writes
  ota_trial::Stored s;
  s.trial = true;
  s.slot = next ? next->label : "";
  write(p, s);
  p.end();
}

void clearTrial() {
  Preferences p;
  if (!p.begin(kNs, false)) return;
  ota_trial::Stored s;
  // As this boot found it: after a trial that passed that is "not undone" (startTrial cleared
  // it), and an image refused after startTrial leaves an earlier rollback reported
  s.rolled = g_rolledBack;
  write(p, s);
  p.end();
}

bool onTrial() { return g_trial; }
bool rolledBack() { return g_rolledBack; }

}  // namespace ota_guard
}  // namespace aether
