// ESP32 Bluedroid implementation of aether::Scanner: passive scan, FastCon advertisements only.
#pragma once

#include <esp_gap_ble_api.h>

#include "aether/hal.h"

namespace aether {

class Esp32Scanner : public Scanner {
 public:
  bool start() override;
  void stop() override;
  bool scanning() const override { return want_; }
  bool poll(ScanResult &out) override;
  uint32_t dropped() const override { return dropped_; }

  // Called from the shared GAP handler (Bluetooth task)
  static void onGapEvent(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param);

 private:
  static volatile bool want_;
  static volatile uint32_t dropped_;
};

}  // namespace aether
