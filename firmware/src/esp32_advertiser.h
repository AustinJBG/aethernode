// ESP32 Bluedroid implementation of aether::Advertiser (raw, non-connectable advertising).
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

  // Errors the controller reported asynchronously (the API calls can still return OK)
  static volatile uint32_t asyncErrors;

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
