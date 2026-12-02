#include "esp32_hci.h"

#include <Arduino.h>
#include <esp32-hal-bt.h>
#include <esp_bt.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include <cstring>

#include "aether/hci_parse.h"

namespace aether {
namespace hci {

namespace {

constexpr uint8_t kH4Command = 0x01;

SemaphoreHandle_t g_lock = nullptr;  // one command at a time
SemaphoreHandle_t g_done = nullptr;  // given when the awaited command completes
volatile uint16_t g_waitFor = 0;
volatile int g_status = 0;
volatile ReportFn g_report = nullptr;
volatile ReportFn g_report2 = nullptr;
bool g_begun = false;

// Controller to host (runs on the controller's task). The parsing is aether/hci_parse (tested).
int onRecv(uint8_t *data, uint16_t len) {
  const hci_parse::Parsed e = hci_parse::event(data, len);
  if (e.kind == hci_parse::Event::CommandComplete || e.kind == hci_parse::Event::CommandStatus) {
    if (e.opcode == g_waitFor) {
      g_status = e.status;
      g_waitFor = 0;
      xSemaphoreGive(g_done);
    }
  } else if (e.kind == hci_parse::Event::AdvReports) {
    hci_parse::reports(e.reports, e.reportsLen, [](const uint8_t *addr, int8_t rssi, const uint8_t *d, uint8_t n) {
      const ReportFn fn = g_report;
      if (fn) fn(addr, rssi, d, n);
      const ReportFn fn2 = g_report2;
      if (fn2) fn2(addr, rssi, d, n);
    });
  }
  return 0;
}

void onSendAvailable() {}

const esp_vhci_host_callback_t kCallbacks = {onSendAvailable, onRecv};

}  // namespace

bool begin() {
  if (g_begun) return true;
  if (!g_lock) g_lock = xSemaphoreCreateMutex();
  if (!g_done) g_done = xSemaphoreCreateBinary();
  if (!g_lock || !g_done) return false;
  // BLE only. We never use Classic, so its memory goes back to the heap for Wi-Fi and the web
  // server. (btStarted() also keeps the core's Bluetooth support linked in, so the Arduino
  // start-up code doesn't free all Bluetooth memory before we get here.)
  if (!btStarted()) esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT);
  if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_IDLE) {
    esp_bt_controller_config_t cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    cfg.mode = ESP_BT_MODE_BLE;
    if (esp_bt_controller_init(&cfg) != ESP_OK) return false;
  }
  if (esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_ENABLED &&
      esp_bt_controller_enable(ESP_BT_MODE_BLE) != ESP_OK)
    return false;
  if (esp_vhci_host_register_callback(&kCallbacks) != ESP_OK) return false;
  g_begun = true;
  if (command(kReset, nullptr, 0, 500) != 0) return g_begun = false;
  // Default event mask plus LE Meta (bit 61), which carries the advertising reports
  const uint8_t mask[8] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x1F, 0x00, 0x20};
  if (command(kSetEventMask, mask, sizeof(mask)) != 0) return g_begun = false;
  return true;
}

int command(uint16_t opcode, const uint8_t *params, uint8_t len, uint32_t timeoutMs) {
  if (!g_begun) return 0x100;
  if (xSemaphoreTake(g_lock, pdMS_TO_TICKS(timeoutMs)) != pdTRUE) return 0x101;
  uint8_t buf[4 + 255];
  buf[0] = kH4Command;
  buf[1] = opcode & 0xFF;
  buf[2] = opcode >> 8;
  buf[3] = len;
  if (len) memcpy(buf + 4, params, len);
  int status = 0x102;
  const uint32_t start = millis();
  while (!esp_vhci_host_check_send_available()) {
    if (millis() - start >= timeoutMs) {
      xSemaphoreGive(g_lock);
      return 0x103;
    }
    vTaskDelay(1);
  }
  xSemaphoreTake(g_done, 0);  // clear a stale give
  g_waitFor = opcode;
  esp_vhci_host_send_packet(buf, 4 + len);
  if (xSemaphoreTake(g_done, pdMS_TO_TICKS(timeoutMs)) == pdTRUE) status = g_status;
  g_waitFor = 0;
  xSemaphoreGive(g_lock);
  return status;
}

void onReport(ReportFn fn) { g_report = fn; }
void onReport2(ReportFn fn) { g_report2 = fn; }

}  // namespace hci
}  // namespace aether
