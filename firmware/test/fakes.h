// Test doubles for the hardware interfaces.
#pragma once

#include <cstring>
#include <string>
#include <vector>

#include "aether/hal.h"

#include <deque>
#include <utility>

// Datagrams waiting to be read, and what was sent
struct FakeUdp : aether::UdpSocket {
  struct Gram {
    std::vector<uint8_t> data;
    uint8_t ip[4];
  };
  std::deque<Gram> in;
  std::vector<std::pair<std::vector<uint8_t>, uint16_t>> sent;
  int reads = 0;
  void push(const std::vector<uint8_t> &d, uint8_t lastOctet = 5) {
    Gram g;
    g.data = d;
    g.ip[0] = 10, g.ip[1] = 0, g.ip[2] = 0, g.ip[3] = lastOctet;
    in.push_back(g);
  }
  int recv(uint8_t *buf, size_t size, uint8_t fromIp[4]) override {
    reads++;
    if (in.empty()) return 0;
    const Gram g = in.front();
    in.pop_front();
    const size_t n = g.data.size() < size ? g.data.size() : size;  // (a longer one is cut, as the chip does)
    memcpy(buf, g.data.data(), n);
    memcpy(fromIp, g.ip, 4);
    return static_cast<int>(n);
  }
  bool send(const uint8_t *, uint16_t port, const uint8_t *data, size_t n) override {
    sent.push_back({std::vector<uint8_t>(data, data + n), port});
    return true;
  }
};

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
