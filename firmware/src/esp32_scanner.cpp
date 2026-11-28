#include "esp32_scanner.h"

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

#include <cstring>

namespace aether {

volatile bool Esp32Scanner::want_ = false;
volatile uint32_t Esp32Scanner::dropped_ = 0;
volatile uint32_t Esp32Scanner::reports_ = 0;
volatile uint32_t Esp32Scanner::fastcon_ = 0;
volatile int Esp32Scanner::startStatus_ = -1;
static QueueHandle_t g_queue = nullptr;

bool Esp32Scanner::start() {
  if (!g_queue) g_queue = xQueueCreate(64, sizeof(ScanResult));
  if (!g_queue) return false;
  esp_ble_scan_params_t p = {};
  p.scan_type = BLE_SCAN_TYPE_PASSIVE;
  p.own_addr_type = BLE_ADDR_TYPE_PUBLIC;
  p.scan_filter_policy = BLE_SCAN_FILTER_ALLOW_ALL;
  p.scan_interval = 0x50;  // 50 ms
  p.scan_window = 0x30;    // 30 ms: leaves the radio time to advertise
  p.scan_duplicate = BLE_SCAN_DUPLICATE_DISABLE;  // we want every repeat, to time the pairing window
  want_ = true;
  startStatus_ = -1;
  // Scanning starts when the stack confirms the parameters (ESP_GAP_BLE_SCAN_PARAM_SET_COMPLETE_EVT)
  return esp_ble_gap_set_scan_params(&p) == ESP_OK;
}

void Esp32Scanner::stop() {
  want_ = false;
  esp_ble_gap_stop_scanning();
}

bool Esp32Scanner::poll(ScanResult &out) { return g_queue && xQueueReceive(g_queue, &out, 0) == pdTRUE; }

void Esp32Scanner::onGapEvent(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param) {
  switch (event) {
    case ESP_GAP_BLE_SCAN_PARAM_SET_COMPLETE_EVT:
      if (want_) esp_ble_gap_start_scanning(0);  // 0 = until stopped
      break;
    case ESP_GAP_BLE_SCAN_START_COMPLETE_EVT:
      startStatus_ = param->scan_start_cmpl.status;
      break;
    case ESP_GAP_BLE_SCAN_RESULT_EVT: {
      if (param->scan_rst.search_evt != ESP_GAP_SEARCH_INQ_RES_EVT || !g_queue) break;
      reports_ = reports_ + 1;
      uint8_t len = 0;
      uint8_t *mfr = esp_ble_resolve_adv_data(param->scan_rst.ble_adv, ESP_BLE_AD_MANUFACTURER_SPECIFIC_TYPE, &len);
      if (!mfr || len < 2 || mfr[0] != 0xf0 || mfr[1] != 0xff) break;  // FastCon only
      fastcon_ = fastcon_ + 1;
      ScanResult r;
      memcpy(r.addr, param->scan_rst.bda, 6);
      r.rssi = static_cast<int8_t>(param->scan_rst.rssi);
      r.mfrLen = len > sizeof(r.mfr) ? sizeof(r.mfr) : len;
      memcpy(r.mfr, mfr, r.mfrLen);
      if (xQueueSend(g_queue, &r, 0) != pdTRUE) dropped_ = dropped_ + 1;
      break;
    }
    default:
      break;
  }
}

}  // namespace aether
