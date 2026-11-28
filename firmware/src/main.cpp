// AetherNode firmware, Phase 1 (protocol proof): drive BR Mesh lights from serial commands and
// measure throughput. Logic lives in lib/aether_core; this file only wires up the hardware.
#include <Arduino.h>

#include <string>

#include "aether/brmesh_driver.h"
#include "aether/console.h"
#include "aether/throughput_test.h"
#include "aether/version.h"
#include "aether_local_config.gen.h"  // generated from config/lights.local.json (git-ignored)
#include "esp32_advertiser.h"

using namespace aether;

static Esp32Advertiser g_adv;
static Esp32Clock g_clock;
static SerialSink g_log;
static BrMeshDriver g_driver(g_adv, g_clock);
static ThroughputTest g_test(g_driver, g_clock, g_log);
static Console g_console(g_driver, g_test, g_log, g_adv);

static std::string g_line;
static uint32_t g_lastAsyncErrors = 0;

void setup() {
  Serial.begin(115200);
  delay(200);
  g_log.printf("\nAetherNode %s (phase 1 protocol proof), reset reason %d\n", AETHER_FW_VERSION,
               (int)esp_reset_reason());

  const bool ok = g_driver.begin();
  g_log.printf("BLE advertiser: %s\n", ok ? "up" : "FAILED");

#if AETHER_HAS_MESH_KEY
  static const uint8_t key[4] = AETHER_MESH_KEY_BYTES;
  g_driver.setMeshKey(key);
  g_log.write("Mesh key: set from config/lights.local.json\n");
#else
  g_log.write("Mesh key: MISSING. Fill in config/lights.local.json and rebuild, or type: key <8 hex>\n");
#endif

  static const uint8_t ids[] = AETHER_LIGHT_IDS;
  std::vector<uint8_t> lights;
  for (uint8_t id : ids)
    if (id != 0) lights.push_back(id);
  g_console.setLightIds(lights);

  g_console.printStatus();
  g_log.write("Type 'help' for commands.\n> ");
}

void loop() {
  while (Serial.available()) {
    const char c = static_cast<char>(Serial.read());
    if (c == '\r' || c == '\n') {
      if (!g_line.empty()) {
        g_log.write("\n");
        g_console.handleLine(g_line);
        g_line.clear();
        g_log.write("> ");
      }
    } else if (c == 0x08 || c == 0x7f) {
      if (!g_line.empty()) g_line.pop_back();
    } else if (g_line.size() < 200) {
      g_line += c;
      Serial.write(c);  // echo
    }
  }

  g_test.tick();
  g_driver.tick();

  const uint32_t errs = Esp32Advertiser::asyncErrors;
  if (errs != g_lastAsyncErrors) {
    g_log.printf("WARN Bluetooth controller reported %lu advertising errors\n", (unsigned long)errs);
    g_lastAsyncErrors = errs;
  }
}
