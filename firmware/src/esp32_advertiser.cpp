#include "esp32_advertiser.h"

#include <Arduino.h>
#include <esp32-hal-bt.h>
#include <esp_bt.h>
#include <esp_bt_main.h>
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
  // BLE only. Arduino's BLE library starts the controller in dual mode (Classic + BLE); we never use
  // Classic, so its memory goes back to the heap, where Wi-Fi and the web server need it.
  // (btStarted() also keeps the core's Bluetooth support linked in, so the Arduino start-up code
  // doesn't free all Bluetooth memory before we get here.)
  if (!btStarted()) esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT);
  if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_IDLE) {
    esp_bt_controller_config_t cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    cfg.mode = ESP_BT_MODE_BLE;
    if (esp_bt_controller_init(&cfg) != ESP_OK) return false;
  }
  if (esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_ENABLED &&
      esp_bt_controller_enable(ESP_BT_MODE_BLE) != ESP_OK)
    return false;
  if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_UNINITIALIZED && esp_bluedroid_init() != ESP_OK) return false;
  if (esp_bluedroid_get_status() != ESP_BLUEDROID_STATUS_ENABLED && esp_bluedroid_enable() != ESP_OK) return false;
  return esp_ble_gap_register_callback(gapHandler) == ESP_OK;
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
