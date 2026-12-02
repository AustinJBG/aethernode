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
  // start() calls that worked, and how long they took in all and at most (microseconds): each is
  // two or three HCI commands, the loop waiting on the controller for every one (O-20)
  static volatile uint32_t starts, startUsTotal, startUsMax;

 private:
  // The parameters the controller has: sent again only when they change (they never do: every
  // message sent them, a quarter of the HCI round trips, O-20). One controller, so static.
  static bool haveParams_;
  static uint16_t paramMin_, paramMax_;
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
