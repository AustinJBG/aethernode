// ESP32 implementation of aether::Scanner over HCI: passive scan, FastCon advertisements only.
#pragma once

#include "aether/hal.h"

namespace aether {

class Esp32Scanner : public Scanner {
 public:
  bool start() override;
  void stop() override;
  bool scanning() const override { return want_; }
  bool poll(ScanResult &out) override;
  uint32_t dropped() const override { return dropped_; }
  uint32_t reportsHeard() const override { return reports_; }
  uint32_t fastconHeard() const override { return fastcon_; }
  int startStatus() const override { return startStatus_; }

 private:
  static void onReport(const uint8_t addr[6], int8_t rssi, const uint8_t *data, uint8_t len);
  static volatile bool want_;
  static volatile uint32_t dropped_;
  static volatile uint32_t reports_;
  static volatile uint32_t fastcon_;
  static volatile int startStatus_;
};

}  // namespace aether
