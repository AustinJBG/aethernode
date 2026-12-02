#include "diag.h"

#include <Arduino.h>
#include <Preferences.h>
#include <esp_attr.h>
#include <esp_core_dump.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <rom/ets_sys.h>

#include <cstdio>
#include <cstring>

#include "aether/loop_stage.h"
#include "aether/version.h"

namespace diag {
namespace {

constexpr uint32_t kMagic = 0xAE7D1A63;  // (...61 before radioStuck, ...62 before stage and route: a new field would be read uninitialised)

// Survives a crash or a watchdog restart (not a power cut)
struct Kept {
  uint32_t magic;
  uint32_t upS;         // uptime, updated every second
  uint32_t failSize;    // the last allocation that failed
  uint32_t failFree;    // free memory then
  uint32_t failBlock;   // the biggest block then
  uint32_t failUpS;
  uint32_t fails;
  char failFn[24];
  uint32_t stuck;  // the watchdog below made it crash: the loop hadn't run for kStuckMs
  uint32_t netStuck;  // netStuck() restarted it: nothing could be sent for this many s
  uint32_t netFree, netBlock;  // memory then
  uint32_t radioStuck, radioError;  // radioStuck() restarted it: every advertisement refused this many s, the last error
  uint8_t stage;   // where the loop was (aether/loop_stage.h, A-43)
  char route[40];  // and the request the web server was answering, "" when none
};
RTC_NOINIT_ATTR Kept g_kept;

Kept g_atBoot;  // what was kept when this boot started
bool g_keptValid = false;
const char *g_restart = "power on";
int g_code = 0;  // esp_reset_reason, or kNetStuckReason
bool g_crashed = false;
std::string g_lastCrash;
uint32_t g_crashes = 0;
volatile uint32_t g_fails = 0;
volatile uint32_t g_beatMs = 0;

void (*volatile g_everySecond)() = nullptr;
// Each task's stack never used so far, in bytes (T-23: the stack sizes were guesses both ways;
// now the status and the 10-minute MEM line show the readings to size them from)
TaskHandle_t g_watchTask = nullptr;
uint32_t g_loopStackFree = 0;

// Watches the main loop from its own task (core 0, above the loop's priority)
void watchTask(void *) {
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(1000));
    if (void (*fn)() = g_everySecond) fn();
    const uint32_t beat = g_beatMs;  // first: a beat after millis() made it wrap (a false "stuck")
    const uint32_t now = millis();
    if (!aether::loop_stage::stuck(now, beat, kStuckMs)) continue;  // (the arithmetic: loop_stage.h, tested)
    const int32_t quiet = aether::loop_stage::quietMs(now, beat);
    g_kept.stuck = quiet / 1000;
    ets_printf("\nSTUCK: the main loop hasn't run for %u s (in %s %s): crashing on purpose to save where it is\n", (unsigned)(quiet / 1000),
               aether::loop_stage::name(g_kept.stage), g_kept.route);
    abort();
  }
}
bool g_lowSaid = false;

// Runs inside the allocator: no allocating, no logging
void IRAM_ATTR onAllocFailed(size_t size, uint32_t caps, const char *fn) {
  (void)caps;
  g_fails++;
  if (g_kept.magic != kMagic) return;
  g_kept.failSize = static_cast<uint32_t>(size);
  g_kept.failFree = static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_8BIT));
  g_kept.failBlock = static_cast<uint32_t>(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
  g_kept.failUpS = g_kept.upS;
  g_kept.fails++;
  size_t i = 0;
  if (fn)
    for (; fn[i] && i < sizeof(g_kept.failFn) - 1; i++) g_kept.failFn[i] = fn[i];
  g_kept.failFn[i] = 0;
}

std::string duration(uint32_t s) {
  char b[32];
  aether::loop_stage::duration(b, sizeof b, s);
  return b;
}

// The crash report: what happened, where, and the call chain to decode against the build
std::string report(int why) {
  if (why == kRadioStuckReason) {
    char n[240];
    snprintf(n, sizeof(n),
             "Bluetooth stuck: the radio refused every advertisement for %u s (last error %08lx), so no light could be sent "
             "to and the node restarted itself after %s. Firmware %s",
             (unsigned)g_atBoot.radioStuck, (unsigned long)g_atBoot.radioError, duration(g_atBoot.upS).c_str(), AETHER_FW_LABEL);
    return n;
  }
  if (why == kNetStuckReason) {
    char n[240];
    snprintf(n, sizeof(n),
             "Network stuck: it was on the network but couldn't send anything for %u s (%u KB free, biggest block %u KB), so the "
             "node restarted itself after %s. Firmware %s",
             (unsigned)g_atBoot.netStuck, (unsigned)(g_atBoot.netFree / 1024), (unsigned)(g_atBoot.netBlock / 1024),
             duration(g_atBoot.upS).c_str(), AETHER_FW_LABEL);
    return n;
  }
  std::string r = why != ESP_RST_PANIC ? "Stuck, restarted by the watchdog"
                  : g_keptValid && g_atBoot.stuck
                      ? "Stuck: the main loop stopped for " + std::to_string(g_atBoot.stuck) + " s, so the node restarted itself"
                      : "Crashed";
  if (g_keptValid) r += " after " + duration(g_atBoot.upS);
  if (g_keptValid && g_atBoot.stuck) {  // where the loop was: the dump below is the watchdog's own task (A-43)
    char where[96];
    char route[sizeof(g_atBoot.route) + 1];
    memcpy(route, g_atBoot.route, sizeof(g_atBoot.route));
    route[sizeof(g_atBoot.route)] = 0;
    aether::loop_stage::describe(where, sizeof where, g_atBoot.stage, route);
    r += std::string(". ") + where;
  }
  char b[160];
  // Out of memory: an allocation failed within a few seconds of the crash
  if (g_keptValid && g_atBoot.fails && aether::loop_stage::failedJustBefore(g_atBoot.upS, g_atBoot.failUpS)) {
    snprintf(b, sizeof(b), ": out of memory (needed %u bytes%s%.*s; %u free, biggest block %u)", (unsigned)g_atBoot.failSize,
             g_atBoot.failFn[0] ? " in " : "", (int)sizeof(g_atBoot.failFn), g_atBoot.failFn, (unsigned)g_atBoot.failFree,
             (unsigned)g_atBoot.failBlock);
    r += b;
  }
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH && CONFIG_ESP_COREDUMP_DATA_FORMAT_ELF
  if (why != ESP_RST_WDT && esp_core_dump_image_check() == ESP_OK) {
    esp_core_dump_summary_t *s = static_cast<esp_core_dump_summary_t *>(calloc(1, sizeof(esp_core_dump_summary_t)));
    if (s && esp_core_dump_get_summary(s) == ESP_OK) {
      char task[17];
      memcpy(task, s->exc_task, 16);
      task[16] = 0;
      snprintf(b, sizeof(b), ". In %s at 0x%08x (cause %u)", task, (unsigned)s->exc_pc, (unsigned)s->ex_info.exc_cause);
      r += b;
      r += ". Calls:";
      for (uint32_t i = 0; i < s->exc_bt_info.depth && i < 16; i++) {
        snprintf(b, sizeof(b), " %08x", (unsigned)s->exc_bt_info.bt[i]);
        r += b;
      }
      if (s->exc_bt_info.corrupted) r += " (incomplete)";
      char sha[9];
      memcpy(sha, s->app_elf_sha256, 8);
      sha[8] = 0;
      r += std::string(". Build ") + sha;
    }
    free(s);
    // Kept (the next crash overwrites it): the whole dump, every task's stack, can be read over USB
    // (esptool read_flash 0x3F0000 0x10000) when the summary isn't enough
  }
#endif
  r += std::string(". Firmware ") + AETHER_FW_LABEL;
  return r;
}

}  // namespace

const char *reasonText(int r) {
  switch (r) {
    case ESP_RST_POWERON: return "power on";
    case ESP_RST_EXT: return "reset button";
    case ESP_RST_SW: return "restart";
    case ESP_RST_PANIC: return "crash";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT: return "stuck (watchdog)";
    case ESP_RST_BROWNOUT: return "power dip";
    case ESP_RST_DEEPSLEEP: return "wake";
    case kNetStuckReason: return "network stuck";
    case kRadioStuckReason: return "Bluetooth stuck";
    default: return "unknown";
  }
}

bool reasonIsCrash(int r) {
  return r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT || r == kNetStuckReason ||
         r == kRadioStuckReason;
}

void begin() {
  g_keptValid = g_kept.magic == kMagic;
  if (g_keptValid) g_atBoot = g_kept;
  const esp_reset_reason_t why = esp_reset_reason();
  g_code = g_keptValid && g_atBoot.netStuck && why == ESP_RST_SW     ? kNetStuckReason
           : g_keptValid && g_atBoot.radioStuck && why == ESP_RST_SW ? kRadioStuckReason
                                                                      : static_cast<int>(why);
  g_restart = reasonText(g_code);
  g_crashed = reasonIsCrash(g_code);
  memset(&g_kept, 0, sizeof(g_kept));
  g_kept.magic = kMagic;
  heap_caps_register_failed_alloc_callback(onAllocFailed);
  g_beatMs = millis();
  xTaskCreatePinnedToCore(watchTask, "loopwatch", 2048, nullptr, 5, &g_watchTask, 0);

  Preferences p;
  if (p.begin("diag", false)) {
    g_crashes = p.getUInt("n", 0);
    if (g_crashed) {
      g_lastCrash = report(g_code);
      g_crashes++;
      p.putUInt("n", g_crashes);
      p.putString("last", g_lastCrash.c_str());
    } else {
      g_lastCrash = p.getString("last", "").c_str();
    }
    p.end();
  }
}

void everySecond(void (*fn)()) { g_everySecond = fn; }

void beat() { g_beatMs = millis(); }

void stage(uint8_t s) {
  g_kept.stage = s;
  if (s != aether::loop_stage::Web) g_kept.route[0] = 0;
}

void route(const char *method, const char *uri) {
  size_t i = 0;
  for (const char *p = method; p && *p && i < sizeof(g_kept.route) - 2; p++) g_kept.route[i++] = *p;
  if (i) g_kept.route[i++] = ' ';
  for (const char *p = uri; p && *p && i < sizeof(g_kept.route) - 1; p++) g_kept.route[i++] = *p;
  g_kept.route[i] = 0;
}

void netStuck(uint32_t seconds) {
  g_kept.netStuck = seconds ? seconds : 1;
  g_kept.netFree = ESP.getFreeHeap();
  g_kept.netBlock = static_cast<uint32_t>(largestBlock());
  Serial.printf("\nSTUCK: on the network but nothing could be sent for %u s (%u KB free, biggest block %u KB): restarting\n",
                (unsigned)seconds, (unsigned)(g_kept.netFree / 1024), (unsigned)(g_kept.netBlock / 1024));
  Serial.flush();
  esp_restart();
}

void radioStuck(uint32_t seconds, uint32_t lastError) {
  g_kept.radioStuck = seconds ? seconds : 1;
  g_kept.radioError = lastError;
  Serial.printf("\nSTUCK: Bluetooth refused every advertisement for %u s (last error %08lx): restarting\n", (unsigned)seconds,
                (unsigned long)lastError);
  Serial.flush();
  esp_restart();
}

int resetCode() { return g_code; }

uint32_t uptimeS() { return static_cast<uint32_t>(esp_timer_get_time() / 1000000); }

uint32_t loopStackFree() { return g_loopStackFree; }
int watchStackFree() { return g_watchTask ? static_cast<int>(uxTaskGetStackHighWaterMark(g_watchTask)) : -1; }

void loop(uint32_t nowMs) {
  g_beatMs = nowMs;
  static uint32_t at = 0;
  if (nowMs - at < 1000) return;  // walking the heap costs a little: once a second
  at = nowMs;
  g_kept.upS = uptimeS();
  g_loopStackFree = uxTaskGetStackHighWaterMark(nullptr);  // (this is the loop's task)
  if (g_kept.upS % 600 == 0)
    Serial.printf("MEM %u KB free, lowest %u KB, biggest block %u KB; stack never used: loop %u, watch %d bytes\n",
                  (unsigned)(ESP.getFreeHeap() / 1024), (unsigned)(ESP.getMinFreeHeap() / 1024),
                  (unsigned)(largestBlock() / 1024), (unsigned)g_loopStackFree, watchStackFree());
  if (memoryLow()) {
    if (!g_lowSaid)
      Serial.printf("WARN memory low: %u KB free, biggest block %u KB\n", (unsigned)(ESP.getFreeHeap() / 1024),
                    (unsigned)(largestBlock() / 1024));
    g_lowSaid = true;
  } else if (ESP.getFreeHeap() > kLowFree + 8 * 1024) {
    g_lowSaid = false;  // well clear again: say it the next time
  }
}

const char *restart() { return g_restart; }
bool crashed() { return g_crashed; }
const std::string &lastCrash() { return g_lastCrash; }
uint32_t crashCount() { return g_crashes; }
uint32_t allocFails() { return g_fails; }
size_t largestBlock() { return heap_caps_get_largest_free_block(MALLOC_CAP_8BIT); }
bool memoryLow() { return ESP.getFreeHeap() < kLowFree || largestBlock() < kLowBlock; }

}  // namespace diag
