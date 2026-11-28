// AetherNode firmware, Phase 1 (protocol proof): drive and pair BR Mesh lights from serial
// commands and measure throughput. Logic lives in lib/aether_core; this file only wires up the hardware.
#include <Arduino.h>

#include <string>

#include "aether/brmesh_driver.h"
#include "aether/console.h"
#include "aether/pairing.h"
#include "aether/throughput_test.h"
#include "aether/version.h"
#include "aether_local_config.gen.h"  // generated from config/lights.local.json (git-ignored)
#include "esp32_advertiser.h"
#include "esp32_scanner.h"

using namespace aether;

static Esp32Advertiser g_adv;
static Esp32Clock g_clock;
static SerialSink g_log;
static BrMeshDriver g_driver(g_adv, g_clock);
static ThroughputTest g_test(g_driver, g_clock, g_log);
static Esp32Scanner g_scanner;
static Pairing g_pairing(g_driver, g_scanner, g_clock, g_log);
static uint32_t hwRandom() { return esp_random(); }
static Console g_console(g_driver, g_test, g_pairing, g_log, g_adv, hwRandom);

static std::string g_line;

// Status LED (the blue LED on the DevKit; the red one is power and always on). Patterns:
//   short blink every 2 s = running, idle
//   steady 2 Hz blink     = scanning for unpaired bulbs
//   fast 8 Hz flicker     = sending pairing packets to a bulb
//   brief flash           = a light command went on air
#ifndef AETHER_STATUS_LED
#define AETHER_STATUS_LED 2
#endif
static void updateLed() {
  static uint32_t lastSends = 0, flashUntil = 0;
  const uint32_t now = millis();
  const uint32_t sends = g_driver.status().sends;
  if (sends != lastSends) {
    lastSends = sends;
    flashUntil = now + 40;
  }
  bool pairing = false;
  for (const auto &b : g_pairing.bulbs()) pairing = pairing || b.pairing;
  bool on;
  if (pairing) on = (now / 62) % 2;
  else if (g_scanner.scanning()) on = (now / 250) % 2;
  else on = (now % 2000) < 60;
  if (!pairing && now < flashUntil) on = !on;
  digitalWrite(AETHER_STATUS_LED, on ? HIGH : LOW);
}
static uint32_t g_lastAsyncErrors = 0;

void setup() {
  Serial.begin(115200);
  pinMode(AETHER_STATUS_LED, OUTPUT);
  delay(200);
  g_log.printf("\nAetherNode %s (phase 1 protocol proof), reset reason %d\n", AETHER_FW_LABEL,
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

  g_pairing.tick();
  g_console.syncPairedLights();
  g_test.tick();
  g_driver.tick();
  updateLed();

  static uint32_t lastDropped = 0;
  if (g_scanner.dropped() != lastDropped) {
    lastDropped = g_scanner.dropped();
    g_log.printf("WARN scan buffer full, %lu results dropped\n", (unsigned long)lastDropped);
  }

  // While scanning, a heartbeat every 10 s shows the radio is hearing things at all
  static uint32_t lastScanBeat = 0;
  if (g_scanner.scanning() && millis() - lastScanBeat >= 10000) {
    lastScanBeat = millis();
    g_log.printf("SCAN heard=%lu fastcon=%lu start=%d\n", (unsigned long)g_scanner.reportsHeard(),
                 (unsigned long)g_scanner.fastconHeard(), g_scanner.startStatus());
  }

  const uint32_t errs = Esp32Advertiser::asyncErrors;
  if (errs != g_lastAsyncErrors) {
    g_log.printf("WARN Bluetooth controller reported %lu advertising errors\n", (unsigned long)errs);
    g_lastAsyncErrors = errs;
  }
}
