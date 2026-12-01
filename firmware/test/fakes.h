// Test doubles for the hardware interfaces.
#pragma once

#include <cstring>
#include <string>
#include <vector>

#include "aether/hal.h"

struct FakeClock : aether::Clock {
  uint32_t ms = 1000;
  uint32_t millis() const override { return ms; }
  uint32_t micros() const override { return ms * 1000; }
};

struct FakeAdvertiser : aether::Advertiser {
  struct Packet {
    std::vector<uint8_t> data;
    aether::AdvParams params;
    uint32_t at;
  };
  const FakeClock *clock = nullptr;
  std::vector<Packet> started;
  int stops = 0;
  bool failNext = false;
  uint32_t failUntil = 0;  // every start before this time is refused (needs clock)
  int attempts = 0;        // start() calls, refused ones too
  bool on = false;
  int tx = -1;

  bool begin() override { return true; }
  bool start(const uint8_t *d, size_t n, const aether::AdvParams &p) override {
    attempts++;
    if (clock && clock->ms < failUntil) return false;
    if (failNext) {
      failNext = false;
      return false;
    }
    started.push_back({std::vector<uint8_t>(d, d + n), p, clock ? clock->ms : 0});
    on = true;
    return true;
  }
  void stop() override {
    stops++;
    on = false;
  }
  bool setTxPower(int level) override {
    tx = level;
    return true;
  }
  int txPower() const override { return tx; }
};

struct CaptureSink : aether::LogSink {
  std::string text;
  void write(const char *t) override { text += t; }
};

#include <deque>

struct FakeScanner : aether::Scanner {
  bool on = false;
  bool refuse = false;  // start() fails, as a radio that won't listen
  std::deque<aether::ScanResult> pending;
  bool start() override {
    if (refuse) return on = false, false;
    on = true;
    return true;
  }
  void stop() override { on = false; }
  bool scanning() const override { return on; }
  bool poll(aether::ScanResult &out) override {
    if (pending.empty()) return false;
    out = pending.front();
    pending.pop_front();
    return true;
  }
  uint32_t dropped() const override { return 0; }
  // Queue an unpaired bulb's identity advertisement
  void identity(const uint8_t dev[6], int8_t rssi = -60) {
    aether::ScanResult r;
    const uint8_t head[6] = {0xf0, 0xff, 0x4e, 0x5b, 0x7a, 0x99};
    memcpy(r.mfr, head, 6);
    memcpy(r.mfr + 6, dev, 6);
    r.mfr[12] = 0xa1, r.mfr[13] = 0xa8;
    const uint8_t dk[4] = {0x5e, 0x36, 0x7b, 0xc4};
    memcpy(r.mfr + 14, dk, 4);
    r.mfrLen = 18;
    r.rssi = rssi;
    memcpy(r.addr, dev, 6);
    pending.push_back(r);
  }
};
