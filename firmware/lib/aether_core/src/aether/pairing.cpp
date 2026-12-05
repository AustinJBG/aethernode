#include "pairing.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

#include "fastcon_codec.h"

namespace aether {

static void hex(const uint8_t *b, size_t n, char *out) {
  static const char *d = "0123456789abcdef";
  for (size_t i = 0; i < n; i++) {
    out[i * 2] = d[b[i] >> 4];
    out[i * 2 + 1] = d[b[i] & 15];
  }
  out[n * 2] = '\0';
}

bool Pairing::startScan() {
  if (!scanner_.start()) return false;
  // A new listen starts a new list: bulbs heard before and not pairing now are forgotten (their
  // light IDs, if they were paired, are in the settings' list by now)
  clear();
  scanStartMs_ = clock_.millis();
  nextWakeMs_ = scanStartMs_;
  return true;
}

void Pairing::stopScan() { scanner_.stop(); }

void Pairing::setUsedIds(const std::vector<uint8_t> &ids) { used_ = ids; }

static std::string codeOf(const SeenBulb &b) {
  char h[25];
  hex(b.info, 6, h);
  hex(b.deviceId, 6, h + 12);
  return h;
}

uint8_t Pairing::knownLight(const SeenBulb &b) const {
  const std::string code = codeOf(b);
  for (const auto &k : known_) {
    std::string c = k.first;
    for (char &ch : c) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
    // 24 digits: the advert's bytes and the device ID. 12: a light paired before the device ID
    // was kept, the advert's bytes alone (they differ from bulb to bulb too).
    if ((c.size() == 24 && c == code) || (c.size() == 12 && code.compare(0, 12, c) == 0)) return k.second;
  }
  return 0;
}

void Pairing::setKnownBulbs(const std::vector<std::pair<std::string, uint8_t>> &codes) {
  known_ = codes;
  // Bulbs already heard: a light just added (paired now) or removed changes what they are
  for (SeenBulb &b : bulbs_) {
    if (b.pairing) continue;
    const uint8_t id = knownLight(b);
    if (id) {
      b.known = true;
      b.lightId = id;
    } else if (b.known) {
      b.known = false;  // its light was deleted: a new bulb again
      b.lightId = 0;
      b.pairSent = false;
    }
  }
}

bool Pairing::pairAgain(uint8_t lightId) {
  if (lightId == 0 || !drv_.hasMeshKey()) return false;
  for (SeenBulb &b : bulbs_)
    if (b.known && b.lightId == lightId && !b.pairing) {
      beginPair(b, lightId, clock_.millis());
      return true;
    }
  return false;
}

bool Pairing::idUsed(uint8_t id) const {
  if (std::find(used_.begin(), used_.end(), id) != used_.end()) return true;
  for (const SeenBulb &b : bulbs_)
    if (b.lightId == id) return true;
  return false;
}

uint8_t Pairing::nextFreeId() const {
  for (int id = 1; id <= 255; id++)
    if (!idUsed(static_cast<uint8_t>(id))) return static_cast<uint8_t>(id);
  return 0;
}

void Pairing::logDevice(const char *tag, const SeenBulb &b, uint32_t now) {
  char dev[13], addr[13], code[13];
  hex(b.deviceId, 6, dev);
  hex(b.addr, 6, addr);
  hex(b.info, 6, code);
  log_.printf("%s dev=%s code=%s addr=%s rssi=%d t=%lu advertised_ms=%lu heard=%lu\n", tag, dev, code, addr,
              b.rssi, (unsigned long)(now - scanStartMs_), (unsigned long)(b.lastMs - b.firstMs), (unsigned long)b.count);
}

void Pairing::onResult(const ScanResult &r, uint32_t now) {
  if (sniff_ && !(r.mfrLen == lastSniffLen_ && memcmp(r.mfr, lastSniff_, r.mfrLen) == 0)) {
    char h[63];
    hex(r.mfr, r.mfrLen, h);
    log_.printf("SNIFF rssi=%d len=%u %s\n", r.rssi, r.mfrLen, h);
    memcpy(lastSniff_, r.mfr, r.mfrLen);
    lastSniffLen_ = r.mfrLen;
  }

  uint8_t dev[6];
  if (!fastcon::parseIdentity(r.mfr, r.mfrLen, dev)) return;

  for (SeenBulb &b : bulbs_) {
    if (memcmp(b.deviceId, dev, 6) != 0) continue;
    const bool back = b.gone;
    if (b.gone) {
      // Advertising again (e.g. power-cycled): start timing a new window
      b.gone = false;
      b.firstMs = now;
      b.count = 0;
      b.lastMs = now;
      b.rssi = r.rssi;
      memcpy(b.addr, r.addr, 6);
      logDevice("BACK", b, now);
    }
    b.lastMs = now;
    b.rssi = r.rssi;
    b.count++;
    if (b.pairing) b.lastHeardWhilePairingMs = now;
    // Quiet, then advertising as unpaired again (power-cycled, nearer the node, say): pair it, as
    // the same light if it had one. (Only after it went quiet: a bulb that kept advertising
    // through its run isn't paired over and over.) Not a light that was already paired before
    // this listen: every bulb advertises after a power-up, paired or not.
    else if (back && autoPair_ && (!b.known || b.pairSent)) {
      const uint8_t id = b.lightId ? b.lightId : nextFreeId();
      if (id) beginPair(b, id, now);
    }
    return;
  }

  SeenBulb b{};
  memcpy(b.deviceId, dev, 6);
  memcpy(b.info, r.mfr + 2, 4);       // F0 FF, then 16 bytes: 0-3 unknown,
  memcpy(b.info + 4, r.mfr + 12, 2);  // 4-9 device ID, 10-11 unknown, 12-15 default key
  memcpy(b.addr, r.addr, 6);
  b.rssi = r.rssi;
  b.firstMs = b.lastMs = now;
  b.count = 1;
  b.lightId = knownLight(b);
  b.known = b.lightId != 0;
  bulbs_.push_back(b);
  char tag[40];
  if (b.known)
    snprintf(tag, sizeof(tag), "SEEN #%u (light %u, already paired)", (unsigned)(bulbs_.size() - 1), b.lightId);
  else
    snprintf(tag, sizeof(tag), "SEEN #%u", (unsigned)(bulbs_.size() - 1));
  logDevice(tag, bulbs_.back(), now);
  if (autoPair_ && !b.known) {
    const uint8_t id = nextFreeId();
    if (id != 0) beginPair(bulbs_.back(), id, now);
  }
}

void Pairing::beginPair(SeenBulb &b, uint8_t lightId, uint32_t now) {
  b.lightId = lightId;
  b.pairing = true;
  b.pairSent = false;
  b.unsure = false;
  b.pairStartMs = now;
  b.pairUntilMs = now + tun_.pairDurationMs;
  b.nextSendMs = now;
  b.provisionsSent = 0;
  b.lastHeardWhilePairingMs = 0;
  char dev[13];
  hex(b.deviceId, 6, dev);
  log_.printf("PAIR start dev=%s light=%u group=%u for %lu ms\n", dev, lightId, tun_.group,
              (unsigned long)tun_.pairDurationMs);
}

bool Pairing::pair(size_t index, uint8_t lightId) {
  if (index >= bulbs_.size() || lightId == 0 || !drv_.hasMeshKey()) return false;
  SeenBulb &b = bulbs_[index];
  if (b.known) lightId = b.lightId;  // an already-paired light stays the same light
  if (b.lightId != lightId && idUsed(lightId)) return false;
  beginPair(b, lightId, clock_.millis());
  return true;
}

size_t Pairing::pairAll() {
  if (!drv_.hasMeshKey()) return 0;
  size_t n = 0;
  const uint32_t now = clock_.millis();
  for (SeenBulb &b : bulbs_) {
    if (b.pairing || b.pairSent || b.gone || b.known) continue;
    const uint8_t id = nextFreeId();
    if (id == 0) break;
    beginPair(b, id, now);
    n++;
  }
  return n;
}

void Pairing::clear() {
  bulbs_.erase(std::remove_if(bulbs_.begin(), bulbs_.end(), [](const SeenBulb &b) { return !b.pairing; }),
               bulbs_.end());
}

void Pairing::printList() {
  const uint32_t now = clock_.millis();
  if (bulbs_.empty()) {
    log_.printf("No unpaired bulbs heard%s\n", scanning() ? " yet" : " (scan is off: 'scan on')");
    return;
  }
  for (size_t i = 0; i < bulbs_.size(); i++) {
    const SeenBulb &b = bulbs_[i];
    char dev[13];
    hex(b.deviceId, 6, dev);
    const char *state = b.pairing ? "pairing" : b.pairSent ? "pair sent" : b.known ? "already paired" : b.gone ? "gone" : "unpaired";
    log_.printf("#%u dev=%s rssi=%d last_heard=%lu ms ago advertised_ms=%lu %s", (unsigned)i, dev, b.rssi,
                (unsigned long)(now - b.lastMs), (unsigned long)(b.lastMs - b.firstMs), state);
    if (b.lightId) log_.printf(" light=%u", b.lightId);
    log_.write("\n");
  }
}

void Pairing::tick() {
  const uint32_t now = clock_.millis();

  ScanResult r;
  while (scanner_.poll(r)) onResult(r, now);

  if (scanner_.scanning() && tun_.wakeIntervalMs > 0 && static_cast<int32_t>(now - nextWakeMs_) >= 0) {
    nextWakeMs_ = now + tun_.wakeIntervalMs;
    uint8_t p[fastcon::kPayloadSize];
    drv_.encoder().encodeWake(p);
    drv_.sendRaw(p);
  }

  for (SeenBulb &b : bulbs_) {
    if (!b.pairing) {
      if (!b.gone && scanner_.scanning() && now - b.lastMs >= tun_.goneMs) {
        b.gone = true;
        logDevice("GONE", b, now);
      }
      continue;
    }
    if (static_cast<int32_t>(now - b.pairUntilMs) >= 0) {
      b.pairing = false;
      b.pairSent = true;
      if (std::find(paired_.begin(), paired_.end(), b.lightId) == paired_.end()) paired_.push_back(b.lightId);
      // "Still advertising" = identity heard in the last 2 s of the run
      const bool still = b.lastHeardWhilePairingMs != 0 && now - b.lastHeardWhilePairingMs < 2000;
      b.unsure = still;
      char dev[13];
      hex(b.deviceId, 6, dev);
      log_.printf("PAIR end dev=%s light=%u sent=%lu still_advertising=%s. Power-cycle the bulb, then try 'on %u'\n",
                  dev, b.lightId, (unsigned long)b.provisionsSent, still ? "yes" : "no", b.lightId);
      if (still)
        log_.printf("WARN light %u may not have taken the key (it was still advertising): check it with Flash\n",
                    b.lightId);
      continue;
    }
    // Keep the raw queue short so light commands and other bulbs still get airtime
    if (static_cast<int32_t>(now - b.nextSendMs) >= 0 && drv_.rawQueueDepth() < 4) {
      b.nextSendMs = now + tun_.pairIntervalMs;
      uint8_t p[fastcon::kPayloadSize];
      drv_.encoder().encodeProvision(b.deviceId, b.lightId, tun_.group, drv_.encoder().meshKey(), p);
      if (drv_.sendRaw(p)) b.provisionsSent++;
    }
  }
}

}  // namespace aether

namespace aether {

std::string Pairing::bulbCode(uint8_t lightId) const {
  for (const SeenBulb &b : bulbs_)
    if (b.lightId == lightId) return codeOf(b);
  return "";
}

}  // namespace aether
