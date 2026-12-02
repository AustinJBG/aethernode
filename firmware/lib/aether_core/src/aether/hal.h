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

// One BLE advertisement heard while scanning (only FastCon ones: manufacturer data F0 FF ...).
struct ScanResult {
  uint8_t addr[6] = {0};
  int8_t rssi = 0;
  uint8_t mfr[31] = {0};  // manufacturer data including the F0 FF company ID
  uint8_t mfrLen = 0;
};

// A passive BLE scanner. Results are buffered and collected with poll() from the main loop.
class Scanner {
 public:
  virtual ~Scanner() = default;
  virtual bool start() = 0;
  virtual void stop() = 0;
  virtual bool scanning() const = 0;
  virtual bool poll(ScanResult &out) = 0;
  virtual uint32_t dropped() const = 0;  // results lost because the buffer was full
  // Diagnostics: advertising reports heard from any device, FastCon ones among them, and the
  // stack's answer to the last scan start (0 = ok, -1 = not confirmed yet, else the error code)
  virtual uint32_t reportsHeard() const { return 0; }
  virtual uint32_t fastconHeard() const { return 0; }
  virtual int startStatus() const { return 0; }
};

// Where console and test output goes (USB serial on the board).
// A UDP socket the inputs are read from (T-07: the reads talked to the chip's sockets directly,
// so nothing of them could be tested off the board)
class UdpSocket {
 public:
  virtual ~UdpSocket() = default;
  // The next waiting datagram into buf: its length, at most `size` (a longer one is cut to `size`),
  // or 0 if none is waiting. fromIp gets the sender's address.
  virtual int recv(uint8_t *buf, size_t size, uint8_t fromIp[4]) = 0;
  virtual bool send(const uint8_t toIp[4], uint16_t port, const uint8_t *data, size_t n) = 0;
};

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
