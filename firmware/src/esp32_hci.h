// Talks to the ESP32's Bluetooth controller directly over HCI (VHCI), with no host stack.
// AetherNode only puts raw non-connectable advertisements on air and runs a passive scan, so the
// few HCI commands below are all it needs; leaving Bluedroid out saves a lot of flash and heap.
#pragma once

#include <cstddef>
#include <cstdint>

namespace aether {
namespace hci {

// Starts the controller in BLE-only mode and resets it. Safe to call more than once.
bool begin();

// Sends one HCI command and waits for its Command Complete (or Command Status).
// Returns the HCI status: 0 is success, 0x100+ means it couldn't be sent or timed out.
int command(uint16_t opcode, const uint8_t *params, uint8_t len, uint32_t timeoutMs = 100);

// LE Advertising Report handler, called on the controller's task for each report
// (address as HCI sends it, least significant byte first).
using ReportFn = void (*)(const uint8_t addrLsbFirst[6], int8_t rssi, const uint8_t *data, uint8_t len);
void onReport(ReportFn fn);
// A second handler, for the Sidus Mesh test
void onReport2(ReportFn fn);

// Opcodes used (OGF << 10 | OCF)
constexpr uint16_t kReset = 0x0C03;
constexpr uint16_t kSetEventMask = 0x0C01;
constexpr uint16_t kLeSetAdvParams = 0x2006;
constexpr uint16_t kLeSetAdvData = 0x2008;
constexpr uint16_t kLeSetAdvEnable = 0x200A;
constexpr uint16_t kLeSetScanParams = 0x200B;
constexpr uint16_t kLeSetScanEnable = 0x200C;

}  // namespace hci
}  // namespace aether
