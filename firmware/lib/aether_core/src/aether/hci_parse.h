// Parsing what the Bluetooth controller sends up (HCI events over VHCI) and the advertising data
// inside them. Pure C++ (T-09): these bytes come off the air from any device in the venue, so
// every length is checked against the buffer, and test_hci runs them under AddressSanitizer.
// esp32_hci.cpp, esp32_scanner.cpp and sidus_mesh.cpp keep only the radio calls.
#pragma once

#include <cstddef>
#include <cstdint>

namespace aether {
namespace hci_parse {

enum class Event : uint8_t { Other, CommandComplete, CommandStatus, AdvReports };

struct Parsed {
  Event kind = Event::Other;
  uint16_t opcode = 0;  // Command Complete / Status: the command it answers
  uint8_t status = 0;   // ... and its status (0 = success)
  const uint8_t *reports = nullptr;  // LE Advertising Report: num_reports and the reports
  size_t reportsLen = 0;
};

// One H4 packet from the controller (0x04, event code, parameter length, parameters)
Parsed event(const uint8_t *h4, size_t len);

// Each report in an LE Advertising Report's parameters (after the subevent code): num_reports,
// then per report event type, address type, address (6, least significant byte first), data
// length, data, RSSI. fn(addr, rssi, data, dataLen) for each complete one; a report that runs
// past the end, and everything after it, is dropped.
template <typename Fn>
void reports(const uint8_t *p, size_t n, Fn fn) {
  if (!p || n < 1) return;
  uint8_t count = p[0];
  size_t i = 1;
  while (count-- && i + 9 <= n) {
    const uint8_t len = p[i + 8];
    if (i + 9 + len + 1 > n) return;
    fn(p + i + 2, static_cast<int8_t>(p[i + 9 + len]), p + i + 9, len);
    i += 9 + len + 1;
  }
}

// Each AD structure in advertising data: fn(type, value, valueLen); returning false stops. A zero
// length or one that runs past the end stops the walk.
template <typename Fn>
void ads(const uint8_t *d, size_t len, Fn fn) {
  if (!d) return;
  for (size_t i = 0; i + 1 < len;) {
    const uint8_t l = d[i];
    if (!l || i + 1 + l > len) return;
    if (!fn(d[i + 1], d + i + 2, static_cast<uint8_t>(l - 1))) return;
    i += 1 + static_cast<size_t>(l);
  }
}

// The first AD structure of this type; false if none
bool findAd(const uint8_t *d, size_t len, uint8_t type, const uint8_t *&value, uint8_t &valueLen);

}  // namespace hci_parse
}  // namespace aether
