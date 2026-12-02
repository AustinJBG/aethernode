#include "esp32_scanner.h"

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

#include <cstring>

#include "aether/hci_parse.h"
#include "esp32_hci.h"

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
  hci::onReport(onReport);
  const uint8_t off[2] = {0, 0};
  hci::command(hci::kLeSetScanEnable, off, 2);  // parameters can't change while scanning
  const uint8_t p[7] = {
      0x00,        // passive
      0x50, 0x00,  // interval 50 ms
      0x30, 0x00,  // window 30 ms: leaves the radio time to advertise
      0x00,        // own address: public
      0x00,        // accept all
  };
  want_ = true;
  startStatus_ = -1;
  // A-149: refused, it isn't scanning (want_ stayed set, and pairing mode ran for 5 minutes
  // hearing nothing)
  const int ps = hci::command(hci::kLeSetScanParams, p, sizeof(p));
  if (ps != 0) return startStatus_ = ps, want_ = false, false;
  const uint8_t on[2] = {1, 0};  // no duplicate filter: we want every repeat, to time the pairing window
  startStatus_ = hci::command(hci::kLeSetScanEnable, on, 2);
  if (startStatus_ != 0) want_ = false;
  return startStatus_ == 0;
}

void Esp32Scanner::stop() {
  want_ = false;
  const uint8_t off[2] = {0, 0};
  hci::command(hci::kLeSetScanEnable, off, 2);
}

bool Esp32Scanner::poll(ScanResult &out) { return g_queue && xQueueReceive(g_queue, &out, 0) == pdTRUE; }

// Runs on the controller's task
void Esp32Scanner::onReport(const uint8_t addr[6], int8_t rssi, const uint8_t *data, uint8_t len) {
  if (!want_ || !g_queue) return;
  reports_ = reports_ + 1;
  // The manufacturer data (AD type 0xFF)
  const uint8_t *mfr = nullptr;
  uint8_t n = 0;
  if (!hci_parse::findAd(data, len, 0xFF, mfr, n)) return;
  if (n < 2 || mfr[0] != 0xf0 || mfr[1] != 0xff) return;  // FastCon only
  fastcon_ = fastcon_ + 1;
  ScanResult r;
  for (int b = 0; b < 6; b++) r.addr[b] = addr[5 - b];  // most significant byte first, as before
  r.rssi = rssi;
  r.mfrLen = n > sizeof(r.mfr) ? sizeof(r.mfr) : n;
  memcpy(r.mfr, mfr, r.mfrLen);
  if (xQueueSend(g_queue, &r, 0) != pdTRUE) dropped_ = dropped_ + 1;
}

}  // namespace aether
