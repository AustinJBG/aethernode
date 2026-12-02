#include "esp32_advertiser.h"

#include <Arduino.h>
#include <esp_bt.h>

#include "esp32_hci.h"

namespace aether {

volatile uint32_t Esp32Advertiser::asyncErrors = 0;
volatile uint32_t Esp32Advertiser::starts = 0, Esp32Advertiser::startUsTotal = 0, Esp32Advertiser::startUsMax = 0;
bool Esp32Advertiser::haveParams_ = false;
uint16_t Esp32Advertiser::paramMin_ = 0, Esp32Advertiser::paramMax_ = 0;

bool Esp32Advertiser::begin() {
  haveParams_ = false;  // (a controller just reset has its defaults)
  return hci::begin();
}

// Advertising is always off here (stop() runs between commands), so the parameters may be set;
// they are only when they differ from what the controller has (O-20: Bluedroid sent them every
// time, and so did this, as one of four blocking HCI commands a message).
volatile bool Esp32Advertiser::paused = false;
volatile uint32_t Esp32Advertiser::lastError = 0;

bool Esp32Advertiser::start(const uint8_t *advData, size_t len, const AdvParams &params) {
  if (len > 31) return false;
  if (paused) return lastError = 4u << 16, false;
  if (advertising_) stop();
  const uint32_t t0 = micros();
  int st = 0;
  if (!haveParams_ || paramMin_ != params.intervalMin || paramMax_ != params.intervalMax) {
    const uint8_t p[15] = {
        static_cast<uint8_t>(params.intervalMin), static_cast<uint8_t>(params.intervalMin >> 8),
        static_cast<uint8_t>(params.intervalMax), static_cast<uint8_t>(params.intervalMax >> 8),
        0x03,                    // ADV_NONCONN_IND
        0x00,                    // own address: public
        0x00, 0, 0, 0, 0, 0, 0,  // peer address (unused)
        0x07,                    // all three channels
        0x00,                    // no filter
    };
    haveParams_ = false;  // (until the controller has taken them)
    st = hci::command(hci::kLeSetAdvParams, p, sizeof(p));
    if (st >= 0x100) return lastError = (1u << 16) | static_cast<uint32_t>(st & 0xFFFF), false;
    if (st) asyncErrors++;
    else haveParams_ = true, paramMin_ = params.intervalMin, paramMax_ = params.intervalMax;
  }
  uint8_t d[32] = {0};
  d[0] = static_cast<uint8_t>(len);
  memcpy(d + 1, advData, len);
  st = hci::command(hci::kLeSetAdvData, d, sizeof(d));
  if (st >= 0x100) return lastError = (2u << 16) | static_cast<uint32_t>(st & 0xFFFF), false;
  if (st) asyncErrors++;
  const uint8_t on = 1;
  st = hci::command(hci::kLeSetAdvEnable, &on, 1);
  if (st >= 0x100) return lastError = (3u << 16) | static_cast<uint32_t>(st & 0xFFFF), false;
  if (st) asyncErrors++;
  advertising_ = true;
  const uint32_t us = micros() - t0;
  starts++;
  startUsTotal += us;
  if (us > startUsMax) startUsMax = us;
  return true;
}

void Esp32Advertiser::stop() {
  if (!advertising_) return;
  const uint8_t off = 0;
  const int st = hci::command(hci::kLeSetAdvEnable, &off, 1);
  if (st && st < 0x100) asyncErrors++;
  advertising_ = false;
}

bool Esp32Advertiser::setTxPower(int level) {
  if (level < 0) {
    txLevel_ = -1;  // takes effect on reboot (stack default)
    return true;
  }
  if (esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_ADV, static_cast<esp_power_level_t>(level)) != ESP_OK) return false;
  txLevel_ = level;
  return true;
}

uint32_t Esp32Clock::millis() const { return ::millis(); }
uint32_t Esp32Clock::micros() const { return ::micros(); }

void SerialSink::write(const char *text) { Serial.print(text); }

}  // namespace aether
