#include "esp32_advertiser.h"

#include <Arduino.h>
#include <esp_bt.h>

#include "esp32_hci.h"

namespace aether {

volatile uint32_t Esp32Advertiser::asyncErrors = 0;

bool Esp32Advertiser::begin() { return hci::begin(); }

// Advertising is always off here (stop() runs between commands), so the parameters can be set
// every time, as Bluedroid did.
volatile bool Esp32Advertiser::paused = false;
volatile uint32_t Esp32Advertiser::lastError = 0;

bool Esp32Advertiser::start(const uint8_t *advData, size_t len, const AdvParams &params) {
  if (len > 31) return false;
  if (paused) return lastError = 4u << 16, false;
  if (advertising_) stop();
  const uint8_t p[15] = {
      static_cast<uint8_t>(params.intervalMin), static_cast<uint8_t>(params.intervalMin >> 8),
      static_cast<uint8_t>(params.intervalMax), static_cast<uint8_t>(params.intervalMax >> 8),
      0x03,                    // ADV_NONCONN_IND
      0x00,                    // own address: public
      0x00, 0, 0, 0, 0, 0, 0,  // peer address (unused)
      0x07,                    // all three channels
      0x00,                    // no filter
  };
  int st = hci::command(hci::kLeSetAdvParams, p, sizeof(p));
  if (st >= 0x100) return lastError = (1u << 16) | static_cast<uint32_t>(st & 0xFFFF), false;
  if (st) asyncErrors++;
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
