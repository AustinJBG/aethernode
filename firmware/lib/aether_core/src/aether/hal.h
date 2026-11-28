// Thin interfaces between the pure logic and the hardware. The ESP32 build implements these in
// firmware/src; tests use fakes.
#pragma once

#include <cstddef>
#include <cstdint>

namespace aether {

class Clock {
 public:
  virtual ~Clock() = default;
  virtual uint32_t millis() const = 0;
  virtual uint32_t micros() const = 0;
};

struct AdvParams {
  uint16_t intervalMin = 0x20;  // units of 0.625 ms; 0x20 (20 ms) is the stack's minimum
  uint16_t intervalMax = 0x40;
};

// A non-connectable BLE advertiser: puts raw advertising data on air until stop().
class Advertiser {
 public:
  virtual ~Advertiser() = default;
  virtual bool begin() = 0;
  virtual bool start(const uint8_t *advData, size_t len, const AdvParams &params) = 0;
  virtual void stop() = 0;
  // TX power level as the ESP32 numbers it (0 = -12 dBm ... 7 = +9 dBm); -1 = stack default.
  virtual bool setTxPower(int level) = 0;
  virtual int txPower() const = 0;
};

// Where console and test output goes (USB serial on the board).
class LogSink {
 public:
  virtual ~LogSink() = default;
  virtual void write(const char *text) = 0;
  void printf(const char *fmt, ...)
#if defined(__GNUC__)
      __attribute__((format(printf, 2, 3)))
#endif
      ;
};

}  // namespace aether
