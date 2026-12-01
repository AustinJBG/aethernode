#include "hci_parse.h"

namespace aether {
namespace hci_parse {

namespace {
constexpr uint8_t kH4Event = 0x04;
constexpr uint8_t kEvtCommandComplete = 0x0E;
constexpr uint8_t kEvtCommandStatus = 0x0F;
constexpr uint8_t kEvtLeMeta = 0x3E;
constexpr uint8_t kLeAdvReport = 0x02;
}  // namespace

Parsed event(const uint8_t *data, size_t len) {
  Parsed r;
  if (!data || len < 3 || data[0] != kH4Event) return r;
  const uint8_t evt = data[1];
  const uint8_t plen = data[2];
  const uint8_t *p = data + 3;
  if (plen + 3u > len) return r;
  if (evt == kEvtCommandComplete && plen >= 4) {  // num packets, opcode, status
    r.kind = Event::CommandComplete;
    r.opcode = static_cast<uint16_t>(p[1] | (p[2] << 8));
    r.status = p[3];
  } else if (evt == kEvtCommandStatus && plen >= 4) {  // status, num packets, opcode
    r.kind = Event::CommandStatus;
    r.status = p[0];
    r.opcode = static_cast<uint16_t>(p[2] | (p[3] << 8));
  } else if (evt == kEvtLeMeta && plen >= 1 && p[0] == kLeAdvReport) {
    r.kind = Event::AdvReports;
    r.reports = p + 1;
    r.reportsLen = plen - 1u;
  }
  return r;
}

bool findAd(const uint8_t *d, size_t len, uint8_t type, const uint8_t *&value, uint8_t &valueLen) {
  bool found = false;
  ads(d, len, [&](uint8_t t, const uint8_t *v, uint8_t n) {
    if (t != type) return true;
    value = v, valueLen = n, found = true;
    return false;
  });
  return found;
}

}  // namespace hci_parse
}  // namespace aether
