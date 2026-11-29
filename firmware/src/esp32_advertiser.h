// ESP32 implementation of aether::Advertiser (raw, non-connectable advertising) over HCI.
#pragma once

#include "aether/hal.h"

namespace aether {

class Esp32Advertiser : public Advertiser {
 public:
  bool begin() override;
  bool start(const uint8_t *advData, size_t len, const AdvParams &params) override;
  void stop() override;
  bool setTxPower(int level) override;
  int txPower() const override { return txLevel_; }

  // Commands the controller answered with an error status
  static volatile uint32_t asyncErrors;
  // Why the last start() failed: the step (1 parameters, 2 data, 3 enable, 4 paused) times
  // 0x10000 plus the HCI result; 0 = none yet
  static volatile uint32_t lastError;
  // While an update is written to flash: nothing starts advertising
  static volatile bool paused;

 private:
  bool advertising_ = false;
  int txLevel_ = -1;
};

class Esp32Clock : public Clock {
 public:
  uint32_t millis() const override;
  uint32_t micros() const override;
};

class SerialSink : public LogSink {
 public:
  void write(const char *text) override;
};

}  // namespace aether
