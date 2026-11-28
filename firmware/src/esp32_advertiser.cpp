#include "esp32_advertiser.h"

#include <Arduino.h>
#include <BLEDevice.h>
#include <esp_bt.h>
#include <esp_gap_ble_api.h>

#include "esp32_scanner.h"

namespace aether {

volatile uint32_t Esp32Advertiser::asyncErrors = 0;

static void gapHandler(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param) {
  Esp32Scanner::onGapEvent(event, param);
  switch (event) {
    case ESP_GAP_BLE_ADV_DATA_RAW_SET_COMPLETE_EVT:
      if (param->adv_data_raw_cmpl.status != ESP_BT_STATUS_SUCCESS) Esp32Advertiser::asyncErrors++;
      break;
    case ESP_GAP_BLE_ADV_START_COMPLETE_EVT:
      if (param->adv_start_cmpl.status != ESP_BT_STATUS_SUCCESS) Esp32Advertiser::asyncErrors++;
      break;
    case ESP_GAP_BLE_ADV_STOP_COMPLETE_EVT:
      if (param->adv_stop_cmpl.status != ESP_BT_STATUS_SUCCESS) Esp32Advertiser::asyncErrors++;
      break;
    default:
      break;
  }
}

bool Esp32Advertiser::begin() {
  BLEDevice::init("aethernode");  // brings up the controller and Bluedroid
  BLEDevice::setCustomGapHandler(gapHandler);
  return true;
}

bool Esp32Advertiser::start(const uint8_t *advData, size_t len, const AdvParams &params) {
  esp_ble_adv_params_t p = {};
  p.adv_int_min = params.intervalMin;
  p.adv_int_max = params.intervalMax;
  p.adv_type = ADV_TYPE_NONCONN_IND;
  p.own_addr_type = BLE_ADDR_TYPE_PUBLIC;
  p.channel_map = ADV_CHNL_ALL;
  p.adv_filter_policy = ADV_FILTER_ALLOW_SCAN_ANY_CON_ANY;

  if (esp_ble_gap_config_adv_data_raw(const_cast<uint8_t *>(advData), len) != ESP_OK) return false;
  if (esp_ble_gap_start_advertising(&p) != ESP_OK) return false;
  advertising_ = true;
  return true;
}

void Esp32Advertiser::stop() {
  if (advertising_) esp_ble_gap_stop_advertising();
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
