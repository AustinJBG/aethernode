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
  bool on = false;
  int tx = -1;

  bool begin() override { return true; }
  bool start(const uint8_t *d, size_t n, const aether::AdvParams &p) override {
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
