#include "sidus_mesh.h"

#include <Arduino.h>
#include <Preferences.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <mbedtls/ccm.h>  // (the self-test checks the Mesh code's own CCM against it)
#include <mbedtls/ecdh.h>
#include <mbedtls/ecp.h>

#include <cstdarg>
#include <cstring>
#include <memory>
#include <new>

#include "aether/config.h"
#include "aether/hci_parse.h"
#include "aether/mesh_net.h"
#include "aether/ring.h"
#include "aether/hal.h"
#include "aether/sidus.h"
#include "esp32_hci.h"

namespace aether {
namespace sidus_mesh {

namespace {

// ---- output ------------------------------------------------------------------------------------

SemaphoreHandle_t g_outLock = nullptr;
// The last 2 KB of what the pairing, scans and the self-test said, for GET /api/sidus. Fixed (O-17:
// a string that grew to 6 KB with the first pairing and never gave it back, copied twice more to
// send it).
Ring<char, 2048> g_out;

void say(const char *fmt, ...) {
  char buf[256];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  Serial.print(buf);
  if (g_outLock && xSemaphoreTake(g_outLock, pdMS_TO_TICKS(50)) == pdTRUE) {
    for (const char *p = buf; *p; p++) {
      if (g_out.full()) g_out.pop_front();  // (the oldest goes)
      g_out.push_back(*p);
    }
    xSemaphoreGive(g_outLock);
  }
}

void hex(const char *label, const uint8_t *p, size_t n) {
  char buf[200];
  size_t o = 0;
  for (size_t i = 0; i < n && o + 3 < sizeof(buf); i++) o += snprintf(buf + o, sizeof(buf) - o, "%02x", p[i]);
  buf[o] = 0;
  say("%s%s\n", label, buf);
}

// ---- crypto ------------------------------------------------------------------------------------
// AES, CMAC, CCM and the key functions are aether/mesh_crypto, the network and transport layers
// aether/mesh_net (T-08: both tested on CI with the published vectors). What's here needs the
// chip: ECDH for provisioning.

using mesh::cmac;
using mesh::k1;
using mesh::s1;

int rng(void *, unsigned char *b, size_t n) {
  esp_fill_random(b, n);
  return 0;
}

struct Ecc {
  mbedtls_ecp_group grp;
  mbedtls_mpi d;
  mbedtls_ecp_point Q;
  Ecc() {
    mbedtls_ecp_group_init(&grp);
    mbedtls_mpi_init(&d);
    mbedtls_ecp_point_init(&Q);
  }
  ~Ecc() {
    mbedtls_ecp_group_free(&grp);
    mbedtls_mpi_free(&d);
    mbedtls_ecp_point_free(&Q);
  }
  bool generate(uint8_t pub[64]) {
    uint8_t b[65];
    size_t n = 0;
    if (mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) || mbedtls_ecp_gen_keypair(&grp, &d, &Q, rng, nullptr) ||
        mbedtls_ecp_point_write_binary(&grp, &Q, MBEDTLS_ECP_PF_UNCOMPRESSED, &n, b, sizeof(b)) || n != 65)
      return false;
    memcpy(pub, b + 1, 64);
    return true;
  }
  bool shared(const uint8_t peer[64], uint8_t secret[32]) {
    uint8_t b[65];
    b[0] = 0x04;
    memcpy(b + 1, peer, 64);
    mbedtls_ecp_point P;
    mbedtls_mpi z;
    mbedtls_ecp_point_init(&P);
    mbedtls_mpi_init(&z);
    bool ok = mbedtls_ecp_point_read_binary(&grp, &P, b, 65) == 0 && mbedtls_ecp_check_pubkey(&grp, &P) == 0 &&
              mbedtls_ecdh_compute_shared(&grp, &z, &P, &d, rng, nullptr) == 0 &&
              mbedtls_mpi_write_binary(&z, secret, 32) == 0;
    mbedtls_ecp_point_free(&P);
    mbedtls_mpi_free(&z);
    return ok;
  }
};

// ---- network state -----------------------------------------------------------------------------

// The node's Sidus network, from the settings (setKeys). Keys that arrive while a job is using the
// old ones wait until it ends (A-80: they were dropped). The sequence number is the node's own and
// lives in NVS: a light drops anything that doesn't count up from what it last saw from us.
mesh::KeyHolder g_keys;
inline const mesh::Net &net() { return g_keys.net(); }
inline uint16_t ownAddr() { return g_keys.own(); }
constexpr uint8_t kTtl = 7;

portMUX_TYPE g_seqMux = portMUX_INITIALIZER_UNLOCKED;
mesh::SeqAlloc g_seq;

// True only if NVS has it (A-138: the write's result wasn't checked, so a failed one was taken as
// done and, after the next restart, numbers were used again)
bool saveSeq(uint32_t upTo) {
  Preferences p;
  if (!p.begin("sidus", false)) return false;
  const bool ok = p.putULong("seq", upTo) == sizeof(uint32_t);
  p.end();
  return ok;
}

// Stores the count ahead when it's due (outside the lock: it writes flash)
void storeSeqIfDue() {
  const uint32_t now = millis();
  uint32_t upTo = 0;
  portENTER_CRITICAL(&g_seqMux);
  const bool due = g_seq.due(now, upTo);
  portEXIT_CRITICAL(&g_seqMux);
  if (!due) return;
  const bool ok = saveSeq(upTo);
  portENTER_CRITICAL(&g_seqMux);
  g_seq.stored(upTo, ok, millis());
  const uint32_t fails = g_seq.fails;
  portEXIT_CRITICAL(&g_seqMux);
  if (!ok)
    say("WARN couldn't store the Sidus sequence count (%lu times): the Aputure lights get nothing until it can\n",
        (unsigned long)fails);
}

// What this board's count belongs to: the keys and the address it has been sending from. When
// either arrives from somewhere else (a backup restored onto a spare, a cluster's keys), the count
// here says nothing about how far the lights have counted that address.
uint32_t g_fp = 0;
bool g_fpKnown = false;
volatile bool g_spent = false;
// The addresses this board has sent from with the network key it has now (SidusSent), and which
// key that is. In NVS beside the count: the settings' list can be replaced under it by a restore.
SidusSent g_sent;
uint32_t g_sentKey = 0;

mesh::KeySet keysOf(const NodeConfig &cfg) {
  mesh::KeySet k;
  k.have = cfg.hasSidusKeys;
  memcpy(k.netKey, cfg.sidusNetKey, 16);
  memcpy(k.appKey, cfg.sidusAppKey, 16);
  k.iv = cfg.sidusIv;
  k.addr = cfg.sidusAddr;
  return k;
}

uint32_t keyMark(const mesh::KeySet &k) {
  if (!k.have) return 0;
  uint32_t h = 2166136261u;
  for (uint8_t b : k.netKey) h = (h ^ b) * 16777619u;
  return h | 1;
}

void saveSent() {
  Preferences p;
  if (!p.begin("sidus", false)) return;
  p.putBytes("sent", g_sent.bits, sizeof(g_sent.bits));
  p.putULong("sk", g_sentKey);
  p.end();
}

// This board sends from `addr` with these keys: noted, once
void noteSent(const mesh::KeySet &k, uint16_t addr) {
  const uint32_t km = keyMark(k);
  bool changed = false;
  if (km != g_sentKey) {  // another network: nothing has been sent on it from here
    g_sent.clear();
    g_sentKey = km;
    changed = true;
  }
  if (km && !g_sent.has(addr)) g_sent.add(addr), changed = true;
  if (changed) saveSent();
}

uint32_t fingerprint(const mesh::KeySet &k) { return sidusFingerprint(k.have, k.netKey, k.addr); }

void saveFp(uint32_t fp) {
  Preferences p;
  if (p.begin("sidus", false)) {
    p.putULong("fp", fp);
    p.end();
  }
  g_fp = fp;
  g_fpKnown = true;
}

void loadSeq() {
  Preferences p;
  uint32_t s = 0;
  if (p.begin("sidus", true)) {
    s = p.getULong("seq", 0);
    if (p.isKey("fp")) g_fp = p.getULong("fp", 0), g_fpKnown = true;
    if (p.getBytesLength("sent") == sizeof(g_sent.bits)) {
      p.getBytes("sent", g_sent.bits, sizeof(g_sent.bits));
      g_sentKey = p.getULong("sk", 0);
    }
    p.end();
  }
  g_seq.begin(s);
  storeSeqIfDue();
}

// The next sequence number; 0 when none is safe to use (the count couldn't be stored). The count
// is stored ahead from loop(), between messages (O-18: it was written inside the encode); here
// only when none is left.
uint32_t nextSeq() {
  portENTER_CRITICAL(&g_seqMux);
  uint32_t s = g_seq.take();
  portEXIT_CRITICAL(&g_seqMux);
  if (s) return s;
  storeSeqIfDue();
  portENTER_CRITICAL(&g_seqMux);
  s = g_seq.take();
  portEXIT_CRITICAL(&g_seqMux);
  return s;
}

// ---- radio -------------------------------------------------------------------------------------

Advertiser *g_adv = nullptr;
AirHandoff g_air;

struct Rx {
  uint8_t type;
  uint8_t len;
  int8_t rssi;
  uint8_t addr[6];  // most significant byte first
  uint8_t d[29];
};
QueueHandle_t g_rx = nullptr;
volatile uint32_t g_rxDropped = 0;

// Diagnostics: every report heard, and devices advertising the mesh GATT services
volatile uint32_t g_reports = 0;
struct Seen {
  uint8_t addr[6];
  uint16_t uuid;
  int8_t rssi;
  uint8_t n;
  uint8_t d[20];
};
Seen g_seen[6];
volatile int g_nSeen = 0;

void noteService(const uint8_t addr[6], int8_t rssi, const uint8_t *sd, uint8_t n) {
  if (n < 2) return;
  const uint16_t uuid = static_cast<uint16_t>(sd[0] | (sd[1] << 8));
  if (uuid != 0x1827 && uuid != 0x1828) return;
  uint8_t a[6];
  for (int b = 0; b < 6; b++) a[b] = addr[5 - b];
  for (int i = 0; i < g_nSeen; i++)
    if (!memcmp(g_seen[i].addr, a, 6) && g_seen[i].uuid == uuid) {
      g_seen[i].rssi = rssi;
      return;
    }
  if (g_nSeen >= 6) return;
  Seen &e = g_seen[g_nSeen];
  memcpy(e.addr, a, 6);
  e.uuid = uuid;
  e.rssi = rssi;
  e.n = static_cast<uint8_t>(n - 2 > 20 ? 20 : n - 2);
  memcpy(e.d, sd + 2, e.n);
  g_nSeen = g_nSeen + 1;
}

void onReport(const uint8_t addr[6], int8_t rssi, const uint8_t *data, uint8_t len) {
  if (!g_air.granted() || !g_rx) return;
  g_reports = g_reports + 1;
  hci_parse::ads(data, len, [&](uint8_t t, const uint8_t *v, uint8_t n) {
    if (t == 0x16) noteService(addr, rssi, v, n);
    if ((t == 0x29 || t == 0x2A || t == 0x2B) && n <= sizeof(Rx::d)) {
      Rx r;
      r.type = t;
      r.len = n;
      r.rssi = rssi;
      for (int b = 0; b < 6; b++) r.addr[b] = addr[5 - b];
      memcpy(r.d, v, r.len);
      if (xQueueSend(g_rx, &r, 0) != pdTRUE) g_rxDropped = g_rxDropped + 1;
    }
    return true;
  });
}

void giveAir();

bool takeAir() {
  g_air.ask();
  for (int i = 0; i < 200 && !g_air.granted(); i++) vTaskDelay(pdMS_TO_TICKS(10));
  if (!g_air.granted()) {
    g_air.done();  // gave up: the light drivers carry on (it used to stay asked for, and they never ran again)
    return false;
  }
  if (g_rx) xQueueReset(g_rx);
  const uint8_t off[2] = {0, 0};
  const int s0 = hci::command(hci::kLeSetScanEnable, off, 2);
  const uint8_t p[7] = {0x00, 0x30, 0x00, 0x30, 0x00, 0x00, 0x00};  // passive, 30 ms of every 30 ms
  const int s1 = hci::command(hci::kLeSetScanParams, p, sizeof(p));
  const uint8_t on[2] = {1, 0};
  const int s2 = hci::command(hci::kLeSetScanEnable, on, 2);
  if (s1 || s2) say("Scan commands: off %d, params %d, on %d\n", s0, s1, s2);
  if (s2 != 0) {
    giveAir();  // the radio wouldn't listen: hand it back, don't keep it
    return false;
  }
  return true;
}

// A-81: a job's scan replaced the bulbs' (pairing mode) and ended it; this puts it back
void (*volatile g_airBack)() = nullptr;

void giveAir() {
  const uint8_t off[2] = {0, 0};
  hci::command(hci::kLeSetScanEnable, off, 2);
  g_adv->stop();
  if (void (*fn)() = g_airBack) fn();
  g_air.done();
}

void airSend(uint8_t adType, const uint8_t *d, size_t n, uint32_t ms = 70) {
  uint8_t ad[31];
  if (n > 29) return;
  ad[0] = static_cast<uint8_t>(n + 1);
  ad[1] = adType;
  memcpy(ad + 2, d, n);
  AdvParams prm;
  prm.intervalMin = 0x20;
  prm.intervalMax = 0x20;
  g_adv->start(ad, n + 2, prm);
  vTaskDelay(pdMS_TO_TICKS(ms));
  g_adv->stop();
}

// ---- network layer: aether/mesh_net ------------------------------------------------------------

void netSend(bool ctl, uint16_t dst, const uint8_t *tp, size_t tpLen, uint32_t seq) {
  if (!seq) return;  // no number is safe to use yet (A-138)
  uint8_t pdu[29];
  const size_t n = mesh::netEncode(net(), ctl, kTtl, seq, ownAddr(), dst, tp, tpLen, pdu);
  if (n) airSend(0x2A, pdu, n, 120);
}

// ---- transport (3.5, 3.6) ---------------------------------------------------------------------------

// Device key of the light being configured (for its replies)
const uint8_t *g_rxDevKey = nullptr;

// Incoming access messages
struct Access {
  uint16_t src;
  uint16_t len;
  uint8_t d[384];
};
Access g_inbox[4];
volatile int g_inHead = 0, g_inTail = 0;

// Incoming segmented message being reassembled
mesh::SarRx g_sar;

// Block ack the light sent for our segmented message
volatile uint16_t g_ackSeqZero = 0xFFFF;
volatile uint32_t g_ackBlock = 0;

void deliver(uint16_t src, const uint8_t *d, size_t n) {
  const int next = (g_inHead + 1) % 4;
  if (next == g_inTail) g_inTail = (g_inTail + 1) % 4;
  Access &a = g_inbox[g_inHead];
  a.src = src;
  a.len = static_cast<uint16_t>(n > sizeof(a.d) ? sizeof(a.d) : n);
  memcpy(a.d, d, a.len);
  g_inHead = next;
}

void sendSegAck(uint16_t dst, uint16_t seqZero, uint32_t block) {
  const uint8_t tp[7] = {0x00,
                         static_cast<uint8_t>((seqZero >> 6) & 0x7F),
                         static_cast<uint8_t>((seqZero & 0x3F) << 2),
                         static_cast<uint8_t>(block >> 24),
                         static_cast<uint8_t>(block >> 16),
                         static_cast<uint8_t>(block >> 8),
                         static_cast<uint8_t>(block)};
  netSend(true, dst, tp, sizeof(tp), nextSeq());
}

void onNetwork(const uint8_t *p, size_t n) {
  mesh::NetRx r;
  // To us, or to 0x0001: the lights answer the provisioner's address there, whoever asked
  if (!mesh::netDecode(net(), p, n, r) || r.src == ownAddr() || (r.dst != ownAddr() && r.dst != 0x0001) || r.tpLen < 1)
    return;
  if (r.ctl) {
    if ((r.tp[0] & 0x7F) == 0x00 && r.tpLen >= 7) {  // Segment Acknowledgment
      g_ackSeqZero = static_cast<uint16_t>(((r.tp[1] & 0x7F) << 6) | (r.tp[2] >> 2));
      g_ackBlock = (static_cast<uint32_t>(r.tp[3]) << 24) | (r.tp[4] << 16) | (r.tp[5] << 8) | r.tp[6];
    }
    return;
  }
  if (!(r.tp[0] & 0x80)) {  // unsegmented
    uint8_t out[16];
    size_t outLen = 0;
    if (mesh::upperDecrypt(net(), g_rxDevKey, r.tp[0], false, r.seq, r.src, r.dst, r.tp + 1, r.tpLen - 1, out, outLen))
      deliver(r.src, out, outLen);
    else say("RX from %04x: couldn't decrypt\n", r.src);
    return;
  }
  uint32_t block = 0;
  const mesh::SarRx::Result got = g_sar.feed(r, block);
  if (got == mesh::SarRx::Result::Nothing) return;
  sendSegAck(r.src, g_sar.seqZero, block);  // (again, if it missed ours)
  if (got != mesh::SarRx::Result::Complete) return;
  uint8_t out[384];
  size_t outLen = 0;
  if (mesh::upperDecrypt(net(), g_rxDevKey, g_sar.hdr, g_sar.szmic, g_sar.seqAuth, r.src, r.dst, g_sar.d, g_sar.total(),
                         out, outLen))
    deliver(r.src, out, outLen);
  else say("RX segmented from %04x: couldn't decrypt\n", r.src);
}

// ---- PB-ADV (5.2.1, 5.3) ------------------------------------------------------------------------------

mesh::PbLink g_link;

void pbSend(uint8_t trans, const uint8_t *gp, size_t n) {
  uint8_t d[29];
  d[0] = g_link.id >> 24;
  d[1] = g_link.id >> 16;
  d[2] = g_link.id >> 8;
  d[3] = g_link.id;
  d[4] = trans;
  memcpy(d + 5, gp, n);
  airSend(0x29, d, 5 + n, 60);
}

void pbAck(uint8_t trans) {
  const uint8_t a = 0x01;
  pbSend(trans, &a, 1);
}

void onPbAdv(const uint8_t *p, size_t n) {
  const bool wasClosed = g_link.closed;
  uint8_t trans = 0;
  if (g_link.feed(p, n, trans)) pbAck(trans);
  if (g_link.closed && !wasClosed) say("PB-ADV link closed by the light, reason %u\n", g_link.closeReason);
  if (g_link.badFcs) {
    g_link.badFcs = false;
    say("PB-ADV: bad FCS on a transaction\n");
  }
}

// Unprovisioned beacons heard
struct Beacon {
  uint8_t uuid[16];
  uint16_t oob;
  int8_t rssi;
  uint8_t addr[6];
};
Beacon g_beacons[6];
int g_nBeacons = 0;

void onBeacon(const Rx &r) {
  if (r.len < 19 || r.d[0] != 0x00) return;  // unprovisioned device beacon
  for (int i = 0; i < g_nBeacons; i++)
    if (!memcmp(g_beacons[i].uuid, r.d + 1, 16)) {
      g_beacons[i].rssi = r.rssi;
      return;
    }
  if (g_nBeacons >= 6) return;
  Beacon &b = g_beacons[g_nBeacons++];
  memcpy(b.uuid, r.d + 1, 16);
  b.oob = static_cast<uint16_t>((r.d[17] << 8) | r.d[18]);
  b.rssi = r.rssi;
  memcpy(b.addr, r.addr, 6);
}

uint32_t g_heard[3];  // PB-ADV, mesh message, beacon packets

// The strongest other beacon, -1 if there's only one
int sidusRunnerUp(const Beacon *b, int n, int best) {
  int r = -1;
  for (int i = 0; i < n; i++)
    if (i != best && (r < 0 || b[i].rssi > b[r].rssi)) r = i;
  return r;
}
constexpr int kPairMarginDb = 10;

// Handles everything heard for up to `ms`
void pump(uint32_t ms) {
  const uint32_t until = millis() + ms;
  Rx r;
  do {
    const int32_t left = static_cast<int32_t>(until - millis());
    if (xQueueReceive(g_rx, &r, pdMS_TO_TICKS(left > 0 ? left : 0)) != pdTRUE) continue;
    if (r.type == 0x29) {
      g_heard[0]++;
      onPbAdv(r.d, r.len);
    } else if (r.type == 0x2A) {
      g_heard[1]++;
      if (net().have) onNetwork(r.d, r.len);
    } else {
      g_heard[2]++;
      onBeacon(r);
    }
  } while (static_cast<int32_t>(until - millis()) > 0);
}

// Sends one provisioning PDU as a transaction until the light acks it (or sends its next PDU)
bool pbTransact(const uint8_t *pdu, size_t n) {
  mesh::PbLink &L = g_link;
  uint8_t g[24];
  const uint8_t segN = n <= 20 ? 0 : static_cast<uint8_t>((n - 20 + 22) / 23);
  L.acked = false;
  for (int attempt = 0; attempt < 30 && !L.closed; attempt++) {
    g[0] = static_cast<uint8_t>(segN << 2);
    g[1] = n >> 8;
    g[2] = n;
    g[3] = mesh::fcs(pdu, n);
    const size_t first = n < 20 ? n : 20;
    memcpy(g + 4, pdu, first);
    pbSend(L.tx, g, 4 + first);
    for (uint8_t i = 1; i <= segN; i++) {
      const size_t off = 20 + (i - 1) * 23;
      const size_t len = n - off < 23 ? n - off : 23;
      g[0] = static_cast<uint8_t>((i << 2) | 2);
      memcpy(g + 1, pdu + off, len);
      pbSend(L.tx, g, 1 + len);
    }
    pump(250);
    if (L.acked || L.rxReady) {
      L.tx = (L.tx + 1) & 0x7F;
      return true;
    }
  }
  say("PB-ADV: no ack for PDU type %02x\n", pdu[0]);
  return false;
}

// Waits for the light's next provisioning PDU
bool pbReceive(uint8_t type, uint8_t *out, size_t len, uint32_t ms = 10000) {
  mesh::PbLink &L = g_link;
  const uint32_t until = millis() + ms;
  while (!L.rxReady && !L.closed && static_cast<int32_t>(until - millis()) > 0) pump(100);
  if (!L.rxReady) {
    say("PB-ADV: nothing from the light (waiting for type %02x)\n", type);
    return false;
  }
  L.rxReady = false;
  if (L.pdu[0] == 0x09) {
    say("Provisioning failed, error %u\n", L.pduLen > 1 ? L.pdu[1] : 0);
    return false;
  }
  if ((L.pdu[0] & 0x3F) != type || L.pduLen != len + 1) {
    say("PB-ADV: expected type %02x (%u bytes), got %02x (%u bytes)\n", type, (unsigned)len + 1, L.pdu[0],
        (unsigned)L.pduLen);
    return false;
  }
  memcpy(out, L.pdu + 1, len);
  return true;
}

void linkClose() {
  const uint8_t g[2] = {(2 << 2) | 3, 0x00};
  for (int i = 0; i < 3; i++) pbSend(0, g, 2);
  g_link.open = false;
}

bool provision(const uint8_t uuid[16], uint16_t addr, uint8_t devKeyOut[16], uint8_t &elements) {
  mesh::PbLink &L = g_link;
  L = mesh::PbLink();
  esp_fill_random(&L.id, 4);
  L.open = true;
  say("Opening PB-ADV link %08lx\n", (unsigned long)L.id);
  uint8_t open[17];
  open[0] = (0 << 2) | 3;
  memcpy(open + 1, uuid, 16);
  for (int i = 0; i < 40 && !L.up; i++) {
    pbSend(0, open, 17);
    pump(200);
  }
  if (!L.up) {
    say("No Link ACK: the light didn't answer on PB-ADV\n");
    L.open = false;
    return false;
  }
  say("Link up\n");
  uint8_t inputs[1 + 11 + 5 + 64 + 64];
  const uint8_t invite[2] = {0x00, 0x05};
  inputs[0] = invite[1];
  if (!pbTransact(invite, 2)) return linkClose(), false;
  uint8_t caps[11];
  if (!pbReceive(0x01, caps, 11)) return linkClose(), false;
  memcpy(inputs + 1, caps, 11);
  say("Capabilities: %u element(s), algorithms %02x%02x, public key type %02x, static OOB %02x, output OOB %u/%02x%02x, "
      "input OOB %u/%02x%02x\n",
      caps[0], caps[1], caps[2], caps[3], caps[4], caps[5], caps[6], caps[7], caps[8], caps[9], caps[10]);
  const uint8_t start[6] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x00};
  memcpy(inputs + 12, start + 1, 5);
  if (!pbTransact(start, 6)) return linkClose(), false;
  Ecc ecc;
  uint8_t pk[65];
  pk[0] = 0x03;
  if (!ecc.generate(pk + 1)) {
    say("Couldn't make a key pair\n");
    return linkClose(), false;
  }
  memcpy(inputs + 17, pk + 1, 64);
  if (!pbTransact(pk, 65)) return linkClose(), false;
  uint8_t devPk[64];
  if (!pbReceive(0x03, devPk, 64)) return linkClose(), false;
  memcpy(inputs + 81, devPk, 64);
  uint8_t secret[32];
  if (!ecc.shared(devPk, secret)) {
    say("The light's public key isn't valid\n");
    return linkClose(), false;
  }
  say("Keys exchanged\n");
  uint8_t confSalt[16], confKey[16], auth[16] = {0}, rnd[16], buf[48];
  s1(inputs, sizeof(inputs), confSalt);
  k1(secret, 32, confSalt, "prck", confKey);
  esp_fill_random(rnd, 16);
  memcpy(buf, rnd, 16);
  memcpy(buf + 16, auth, 16);
  uint8_t conf[17];
  conf[0] = 0x05;
  cmac(confKey, buf, 32, conf + 1);
  if (!pbTransact(conf, 17)) return linkClose(), false;
  uint8_t devConf[16];
  if (!pbReceive(0x05, devConf, 16)) return linkClose(), false;
  uint8_t rp[17];
  rp[0] = 0x06;
  memcpy(rp + 1, rnd, 16);
  if (!pbTransact(rp, 17)) return linkClose(), false;
  uint8_t devRnd[16];
  if (!pbReceive(0x06, devRnd, 16)) return linkClose(), false;
  memcpy(buf, devRnd, 16);
  uint8_t check[16];
  cmac(confKey, buf, 32, check);
  if (memcmp(check, devConf, 16)) {
    say("The light's confirmation doesn't match\n");
    return linkClose(), false;
  }
  say("Confirmation matches\n");
  uint8_t provSalt[16], sessKey[16], sessNonce[16];
  memcpy(buf, confSalt, 16);
  memcpy(buf + 16, rnd, 16);
  memcpy(buf + 32, devRnd, 16);
  s1(buf, 48, provSalt);
  k1(secret, 32, provSalt, "prsk", sessKey);
  k1(secret, 32, provSalt, "prsn", sessNonce);
  uint8_t devKey[16];
  k1(secret, 32, provSalt, "prdk", devKey);
  uint8_t data[25];
  memcpy(data, net().netKey, 16);
  data[16] = data[17] = 0;  // NetKey index 0
  data[18] = 0;             // flags
  data[19] = static_cast<uint8_t>(net().iv >> 24);
  data[20] = static_cast<uint8_t>(net().iv >> 16);
  data[21] = static_cast<uint8_t>(net().iv >> 8);
  data[22] = static_cast<uint8_t>(net().iv);
  data[23] = addr >> 8;
  data[24] = addr;
  uint8_t dp[1 + 25 + 8];
  dp[0] = 0x07;
  if (!mesh::ccmEnc(sessKey, sessNonce + 3, data, 25, dp + 1, dp + 26, 8)) return linkClose(), false;
  if (!pbTransact(dp, sizeof(dp))) return linkClose(), false;
  uint8_t none[1];
  if (!pbReceive(0x08, none, 0)) return linkClose(), false;
  linkClose();
  memcpy(devKeyOut, devKey, 16);
  elements = caps[0] ? caps[0] : 1;
  say("Provisioned: the light is node %04x (%u element(s))\n", addr, elements);
  return true;
}

// ---- access messages --------------------------------------------------------------------------------

// Sends an access message to a light, with its device key (configuration) or, devKey null, the app key
void sendAccess(uint16_t dst, const uint8_t *devKey, const uint8_t *acc, size_t n) {
  const bool dev = devKey != nullptr;
  const uint32_t seq = nextSeq();
  if (!seq || n > 380) return;  // (no number is safe to use yet: A-138)
  uint8_t nonce[13], upper[384 + 4];
  mesh::appNonce(net(), nonce, dev, false, seq, ownAddr(), dst);
  if (!mesh::ccmEnc(dev ? devKey : net().appKey, nonce, acc, n, upper, upper + n, 4)) return;
  const size_t un = n + 4;
  const uint8_t hdr = dev ? 0x00 : static_cast<uint8_t>(0x40 | net().aid);
  uint8_t tp[16];
  if (un <= 15) {
    tp[0] = hdr;
    memcpy(tp + 1, upper, un);
    netSend(false, dst, tp, 1 + un, seq);
    return;
  }
  const uint8_t segN = static_cast<uint8_t>((un - 1) / 12);
  const uint16_t seqZero = seq & 0x1FFF;
  const uint32_t all = (1u << (segN + 1)) - 1;
  g_ackSeqZero = 0xFFFF;
  g_ackBlock = 0;
  for (int round = 0; round < 5; round++) {
    const uint32_t have = g_ackSeqZero == seqZero ? g_ackBlock : 0;
    if ((have & all) == all) return;
    for (uint8_t o = 0; o <= segN; o++) {
      if (have & (1u << o)) continue;
      const size_t off = o * 12;
      const size_t len = un - off < 12 ? un - off : 12;
      tp[0] = static_cast<uint8_t>(0x80 | hdr);
      tp[1] = static_cast<uint8_t>((seqZero >> 6) & 0x7F);
      tp[2] = static_cast<uint8_t>(((seqZero & 0x3F) << 2) | (o >> 3));
      tp[3] = static_cast<uint8_t>(((o & 7) << 5) | segN);
      memcpy(tp + 4, upper + off, len);
      netSend(false, dst, tp, 4 + len, (round == 0 && o == 0) ? seq : nextSeq());
    }
    pump(400);
  }
}

// Waits for an access message starting with `op` (1 or 2 bytes)
bool await(const uint8_t *op, size_t opLen, Access &out, uint32_t ms) {
  const uint32_t until = millis() + ms;
  for (;;) {
    while (g_inTail != g_inHead) {
      Access &a = g_inbox[g_inTail];
      g_inTail = (g_inTail + 1) % 4;
      if (a.len >= opLen && !memcmp(a.d, op, opLen)) {
        out = a;
        return true;
      }
      char b[40];
      size_t o = 0;
      for (size_t i = 0; i < a.len && i < 12; i++) o += snprintf(b + o, sizeof(b) - o, "%02x", a.d[i]);
      say("RX from %04x: %s%s\n", a.src, b, a.len > 12 ? "..." : "");
    }
    if (static_cast<int32_t>(until - millis()) <= 0) return false;
    pump(100);
  }
}

Access g_msg;  // big, kept off the task's stack

bool request(uint16_t addr, const uint8_t *devKey, const uint8_t *acc, size_t n, const uint8_t *op, size_t opLen,
             const char *what) {
  for (int i = 0; i < 4; i++) {
    sendAccess(addr, devKey, acc, n);
    if (await(op, opLen, g_msg, 2500)) return true;
    say("%s: no answer yet\n", what);
  }
  say("%s: no answer\n", what);
  return false;
}

// Gives a newly provisioned light the app key and binds it to every model. A-136: it said done
// when the Sidus (vendor) model's bind got no answer, and the light never reacted; replies too
// short were read past their end.
bool configure(uint16_t addr, const uint8_t devKey[16]) {
  g_rxDevKey = devKey;
  const uint8_t getComp[3] = {0x80, 0x08, 0x00};
  const uint8_t compStatus[1] = {0x02};
  if (!request(addr, devKey, getComp, 3, compStatus, 1, "Composition Data Get")) return false;
  if (g_msg.len < 2) return say("Composition Data: no data\n"), false;
  // keep the composition (page 0: CID, PID, VID, CRPL, features, then the elements)
  // (on the heap for the pairing only: it was 384 bytes held for good, 0.31.0)
  std::unique_ptr<uint8_t[]> compBuf(new (std::nothrow) uint8_t[sizeof(g_msg.d)]);
  if (!compBuf) return say("Composition Data: no memory to keep it\n"), false;
  uint8_t *const comp = compBuf.get();
  const size_t compLen = g_msg.len - 2u;
  memcpy(comp, g_msg.d + 2, compLen);
  if (compLen >= 10)
    say("Composition: company %02x%02x, product %02x%02x, version %02x%02x, features %02x%02x\n", comp[1], comp[0],
        comp[3], comp[2], comp[5], comp[4], comp[9], comp[8]);
  uint8_t add[1 + 3 + 16];
  add[0] = 0x00;
  add[1] = add[2] = add[3] = 0;  // NetKey index 0, AppKey index 0
  memcpy(add + 4, net().appKey, 16);
  const uint8_t appStatus[2] = {0x80, 0x03};
  if (!request(addr, devKey, add, sizeof(add), appStatus, 2, "AppKey Add")) return false;
  if (g_msg.len < 3) return say("AppKey Add: no status\n"), false;
  say("AppKey Add: status %u\n", g_msg.d[2]);
  if (g_msg.d[2] != 0 && g_msg.d[2] != 6) return false;
  // bind the app key to every model but the configuration ones
  size_t vendor = 0, vendorBound = 0;
  const bool whole = mesh::forEachModel(comp, compLen, [&](uint8_t elem, bool isVendor, const uint8_t *id, size_t ml) {
    const uint16_t ea = static_cast<uint16_t>(addr + elem);
    const uint16_t id0 = static_cast<uint16_t>(id[0] | (id[1] << 8));
    if (!isVendor && (id0 == 0x0000 || id0 == 0x0001)) return;
    uint8_t bind[2 + 2 + 2 + 4] = {0x80, 0x3D, static_cast<uint8_t>(ea), static_cast<uint8_t>(ea >> 8), 0x00, 0x00};
    memcpy(bind + 6, id, ml);
    const uint8_t bindStatus[2] = {0x80, 0x3E};
    const bool answered = request(addr, devKey, bind, 6 + ml, bindStatus, 2, "Model App Bind") && g_msg.len >= 3;
    const int status = answered ? g_msg.d[2] : -1;
    if (isVendor) {
      vendor++;
      if (status == 0) vendorBound++;
      say("Bind element %04x vendor model %02x%02x:%02x%02x: %s %d\n", ea, bind[7], bind[6], bind[9], bind[8],
          answered ? "status" : "no answer", status);
    } else {
      say("Bind element %04x model %04x: %s %d\n", ea, id0, answered ? "status" : "no answer", status);
    }
  });
  if (!whole) say("Composition: it stops partway (%u bytes)\n", (unsigned)compLen);
  if (!vendor || vendorBound != vendor) {
    say("The Sidus model wasn't bound (%u of %u): the light wouldn't answer commands\n", (unsigned)vendorBound,
        (unsigned)vendor);
    return false;
  }
  say("Configured\n");
  return true;
}

// ---- self-test ------------------------------------------------------------------------------------------

bool unhex(const char *s, uint8_t *o, size_t n) {
  for (size_t i = 0; i < n; i++) {
    unsigned v;
    if (sscanf(s + 2 * i, "%2x", &v) != 1) return false;
    o[i] = static_cast<uint8_t>(v);
  }
  return true;
}

int g_pass = 0, g_fail = 0;
void check(const char *name, const uint8_t *got, const char *want) {
  uint8_t w[64];
  const size_t n = strlen(want) / 2;
  unhex(want, w, n);
  const bool ok = !memcmp(got, w, n);
  (ok ? g_pass : g_fail)++;
  say("%s %s\n", ok ? "PASS" : "FAIL", name);
  if (!ok) hex("  got  ", got, n);
}

void selftest() {
  g_pass = g_fail = 0;
  uint8_t k[16], m[64], o[32];
  unhex("2b7e151628aed2a6abf7158809cf4f3c", k, 16);
  cmac(k, m, 0, o);
  check("AES-CMAC, empty (RFC 4493)", o, "bb1d6929e95937287fa37d129b756746");
  unhex("6bc1bee22e409f96e93d7e117393172a", m, 16);
  cmac(k, m, 16, o);
  check("AES-CMAC, 16 bytes (RFC 4493)", o, "070a16b46b4d4144f79bdd9dd04a287c");
  unhex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e5130c81c46a35ce411", m, 40);
  cmac(k, m, 40, o);
  check("AES-CMAC, 40 bytes (RFC 4493)", o, "dfa66747de9ae63030ca32611497c827");
  s1("test", o);
  check("s1 (Mesh 8.1.1)", o, "b73cefbd641ef2ea598c2b6efb62f79c");
  uint8_t n[16], salt[16], p[16];
  unhex("3216d1509884b533248541792b877f98", n, 16);
  unhex("2ba14ffa0df84a2831938d57d276cab4", salt, 16);
  unhex("5a09d60797eeb4478aada59db3352a0d", p, 16);
  k1(n, 16, salt, p, 16, o);
  check("k1 (Mesh 8.1.2)", o, "f6ed15a8934afbe7d83e8dcb57fcf5d7");
  unhex("f7a2a44f8e8a8029064f173ddc1e2b00", n, 16);
  uint8_t nid, enc[16], priv[16];
  const uint8_t p0 = 0;
  mesh::k2(n, &p0, 1, nid, enc, priv);
  check("k2 NID (Mesh 8.1.3)", &nid, "7f");
  check("k2 encryption key", enc, "9f589181a0f50de73c8070c7a6d27f46");
  check("k2 privacy key", priv, "4c715bd4a64b938f99b453351653124f");
  mesh::k3(n, o);
  check("k3 (Mesh 8.1.4)", o, "ff046958233db014");
  unhex("3216d1509884b533248541792b877f98", n, 16);
  o[0] = mesh::k4(n);
  check("k4 (Mesh 8.1.5)", o, "38");
  // Mesh 8.3.1, message #1: a control message, run through the network layer with the sample keys,
  // on a network of its own (A-135: the live keys and count were swapped out under the sender)
  mesh::Net t;
  t.have = true;
  unhex("7dd7364cd842ad18c17c2b820c84c3d6", t.netKey, 16);
  t.iv = 0x12345678;
  memcpy(t.appKey, t.netKey, 16);
  t.derive();
  check("Message #1 NID", &t.nid, "68");
  check("Message #1 encryption key", t.enc, "0953fa93e7caac9638f58820220a398e");
  check("Message #1 privacy key", t.priv, "8b84eedec100067d670971dd2aa700cf");
  uint8_t tp[11], pdu[29];
  unhex("034b50057e400000010000", tp, 11);
  const size_t len = mesh::netEncode(t, true, 0, 1, 0x1201, 0xfffd, tp, 11, pdu);
  check("Message #1 network PDU", pdu, "68eca487516765b5e5bfdacbaf6cb7fb6bff871f035444ce83a670df");
  mesh::NetRx r;
  const bool back = len && mesh::netDecode(t, pdu, len, r) && r.ctl && r.seq == 1 && r.src == 0x1201 && r.dst == 0xfffd &&
                    r.tpLen == 11 && !memcmp(r.tp, tp, 11);
  (back ? g_pass : g_fail)++;
  say("%s Message #1 decodes back\n", back ? "PASS" : "FAIL");
  // Sidus payloads (ESP-LIGHTING-DESK docs/PROTOCOL.md)
  sidus::intensity(o, 100);
  check("Sidus 10%", o, "a80000000000000019" "8f");
  sidus::cct(o, 3200, 220);
  check("Sidus CCT 3200 K 22%", o, "0e00000000400114378" "2");
  sidus::power(o, true);
  check("Sidus on", o, "8d0000000000000001" "8c");
  // ECDH: two key pairs agree
  {
    Ecc a, b;
    uint8_t pa[64], pb[64], sa[32], sb[32];
    const bool ok = a.generate(pa) && b.generate(pb) && a.shared(pb, sa) && b.shared(pa, sb) && !memcmp(sa, sb, 32);
    (ok ? g_pass : g_fail)++;
    say("%s ECDH P-256 key agreement\n", ok ? "PASS" : "FAIL");
  }
  // AES-CCM: the firmware's own (aether/mesh_crypto) against mbedTLS's, on random data, and back
  {
    uint8_t key[16], nonce[13], msg[20], ct[20], mic[4], ct2[20], mic2[4], pt[20];
    esp_fill_random(key, 16);
    esp_fill_random(nonce, 13);
    esp_fill_random(msg, 20);
    mbedtls_ccm_context c;
    mbedtls_ccm_init(&c);
    const bool ref = mbedtls_ccm_setkey(&c, MBEDTLS_CIPHER_ID_AES, key, 128) == 0 &&
                     mbedtls_ccm_encrypt_and_tag(&c, 20, nonce, 13, nullptr, 0, msg, ct2, mic2, 4) == 0;
    mbedtls_ccm_free(&c);
    const bool ok = ref && mesh::ccmEnc(key, nonce, msg, 20, ct, mic, 4) && !memcmp(ct, ct2, 20) && !memcmp(mic, mic2, 4) &&
                    mesh::ccmDec(key, nonce, ct, 20, pt, mic, 4) && !memcmp(pt, msg, 20);
    (ok ? g_pass : g_fail)++;
    say("%s AES-CCM matches mbedTLS\n", ok ? "PASS" : "FAIL");
  }
  say("Self-test: %d passed, %d failed\n", g_pass, g_fail);
}

// ---- jobs: pairing, reset, diagnostics --------------------------------------------------------------

void scanBeacons(uint32_t ms, bool stopOnFirst = false) {
  g_nBeacons = 0;
  g_nSeen = 0;
  g_reports = 0;
  g_heard[0] = g_heard[1] = g_heard[2] = 0;
  const uint32_t until = millis() + ms;
  while (static_cast<int32_t>(until - millis()) > 0) {
    pump(250);
    if (stopOnFirst && g_nBeacons) {
      pump(600);  // another light may be close behind
      break;
    }
  }
  say("Heard %lu adverts in all: %lu PB-ADV, %lu mesh, %lu beacons (%lu dropped)\n", (unsigned long)g_reports,
      (unsigned long)g_heard[0], (unsigned long)g_heard[1], (unsigned long)g_heard[2], (unsigned long)g_rxDropped);
  for (int i = 0; i < g_nBeacons; i++) {
    const Beacon &b = g_beacons[i];
    char u[33];
    for (int j = 0; j < 16; j++) snprintf(u + 2 * j, 3, "%02x", b.uuid[j]);
    say("  unprovisioned %02x:%02x:%02x:%02x:%02x:%02x rssi %d uuid %s oob %04x\n", b.addr[0], b.addr[1], b.addr[2],
        b.addr[3], b.addr[4], b.addr[5], b.rssi, u, b.oob);
  }
  for (int i = 0; i < g_nSeen; i++) {
    const Seen &e = g_seen[i];
    say("  %s %02x:%02x:%02x:%02x:%02x:%02x rssi %d\n", e.uuid == 0x1827 ? "provisioning service" : "proxy service",
        e.addr[0], e.addr[1], e.addr[2], e.addr[3], e.addr[4], e.addr[5], e.rssi);
  }
}

enum class JobKind : uint8_t { Line, Pair, Reset, Battery };

// Battery readings, by light address
struct BatterySeen {
  uint16_t addr = 0;
  sidus::Battery b;
  uint32_t atMs = 0;
};
BatterySeen g_batteries[8];
portMUX_TYPE g_battMux = portMUX_INITIALIZER_UNLOCKED;
volatile bool g_outputWaiting = false;
struct BatteryMiss {
  uint16_t addr = 0;
  uint8_t n = 0;
};
BatteryMiss g_battMiss[8];  // (by address: the oldest goes when it's full)

void noteBatteryAnswer(uint16_t addr, bool answered) {
  portENTER_CRITICAL(&g_battMux);
  int slot = -1;
  for (int i = 0; i < 8; i++)
    if (g_battMiss[i].addr == addr) slot = i;
  for (int i = 0; i < 8 && slot < 0; i++)
    if (!g_battMiss[i].addr) slot = i;
  if (slot < 0) slot = 0;
  g_battMiss[slot].addr = addr;
  g_battMiss[slot].n = answered ? 0 : static_cast<uint8_t>(g_battMiss[slot].n < 255 ? g_battMiss[slot].n + 1 : 255);
  portEXIT_CRITICAL(&g_battMux);
}

// Asks a light for its battery and waits for its answer (to us or to 0x0001)
void readBattery(uint16_t addr) {
  uint8_t acc[1 + sidus::kPayload];
  acc[0] = sidus::kOpcode;
  sidus::batteryAsk(acc + 1);
  const uint8_t op[1] = {sidus::kOpcode};
  {  // one try: the next is a minute away, and the radio is the lights'
    sendAccess(addr, nullptr, acc, sizeof(acc));
    const uint32_t until = millis() + 500;
    while (static_cast<int32_t>(until - millis()) > 0) {
      if (g_outputWaiting) return;  // a cue, a fader: the lights first (asked again in a minute)
      Access a;
      const uint32_t left = until - millis();
      if (!await(op, 1, a, left < 50 ? left : 50)) continue;
      sidus::Battery b;
      if (a.src != addr || a.len != 1 + sidus::kPayload || !sidus::parseBattery(a.d + 1, b)) continue;
      portENTER_CRITICAL(&g_battMux);
      // Its own slot, else a free one, else the oldest
      int slot = -1;
      for (int i = 0; i < 8; i++)
        if (g_batteries[i].addr == addr) slot = i;
      for (int i = 0; i < 8 && slot < 0; i++)
        if (!g_batteries[i].addr) slot = i;
      if (slot < 0) {
        slot = 0;
        for (int i = 1; i < 8; i++)
          if (millis() - g_batteries[i].atMs > millis() - g_batteries[slot].atMs) slot = i;
      }
      g_batteries[slot].addr = addr, g_batteries[slot].b = b, g_batteries[slot].atMs = millis();
      portEXIT_CRITICAL(&g_battMux);
      noteBatteryAnswer(addr, true);
      return;
    }
    noteBatteryAnswer(addr, false);  // the whole wait, and no answer
  }
}

struct Job {
  JobKind kind;
  uint16_t addr;
  uint8_t devKey[16];
  char line[48];
};
QueueHandle_t g_jobs = nullptr;
volatile bool g_busy = false;

SemaphoreHandle_t g_pairLock = nullptr;
std::string g_pairState = "idle", g_pairMsg;
volatile bool g_pairedReady = false;
Paired g_paired;

void setPair(const char *state, const std::string &msg) {
  if (g_pairLock && xSemaphoreTake(g_pairLock, pdMS_TO_TICKS(100)) == pdTRUE) {
    g_pairState = state;
    g_pairMsg = msg;
    xSemaphoreGive(g_pairLock);
  }
  say("Aputure pairing: %s%s%s\n", state, msg.empty() ? "" : ", ", msg.c_str());
}

// Reset jobs, by light address, for the page (A-137: Remove dropped the light's device key at once,
// though the reset might never arrive)
struct ResetSeen {
  uint16_t addr = 0;
  volatile uint8_t state = 0;  // ResetState
};
ResetSeen g_resets[4];
portMUX_TYPE g_resetMux = portMUX_INITIALIZER_UNLOCKED;
void noteReset(uint16_t addr, ResetState st) {
  portENTER_CRITICAL(&g_resetMux);
  int slot = -1;
  for (int i = 0; i < 4; i++)
    if (g_resets[i].addr == addr) slot = i;
  for (int i = 0; i < 4 && slot < 0; i++)
    if (!g_resets[i].addr || g_resets[i].state != static_cast<uint8_t>(ResetState::Resetting)) slot = i;
  if (slot < 0) slot = 0;
  g_resets[slot].addr = addr;
  g_resets[slot].state = static_cast<uint8_t>(st);
  portEXIT_CRITICAL(&g_resetMux);
}

bool resetNode(uint16_t addr, const uint8_t devKey[16]) {
  const uint8_t reset[2] = {0x80, 0x49}, status[2] = {0x80, 0x4A};
  g_rxDevKey = devKey;
  const bool ok = request(addr, devKey, reset, 2, status, 2, "Node Reset");
  g_rxDevKey = nullptr;
  return ok;
}

void pair(uint16_t addr) {
  if (!net().have) return setPair("failed", "no Sidus keys"), void();
  setPair("scanning", "looking for a light waiting to pair");
  scanBeacons(15000, true);
  if (!g_nBeacons)
    return setPair("failed", "no light waiting to pair heard. Reset the light's Bluetooth (in its menu) and keep it close"),
           void();
  int best = 0;
  for (int i = 1; i < g_nBeacons; i++)
    if (g_beacons[i].rssi > g_beacons[best].rssi) best = i;
  // A-139: another device waiting to pair close behind may be someone else's light (another
  // crew's, at a venue): it used to take the strongest, whoever's it was. Not a guess: say so.
  const int second = sidusRunnerUp(g_beacons, g_nBeacons, best);
  if (second >= 0 && g_beacons[best].rssi - g_beacons[second].rssi < kPairMarginDb)
    return setPair("failed", std::to_string(g_nBeacons) + " devices are waiting to pair (" + std::to_string(g_beacons[best].rssi) +
                                 " and " + std::to_string(g_beacons[second].rssi) +
                                 " dBm). Reset only the light to add, or hold it closer to the node than the others"),
           void();
  setPair("pairing", "found one at " + std::to_string(g_beacons[best].rssi) + " dBm");
  uint8_t devKey[16], elements = 1;
  if (!provision(g_beacons[best].uuid, addr, devKey, elements))
    return setPair("failed", "the light didn't finish pairing. Try again, closer to the node"), void();
  setPair("configuring", "");
  pump(1500);  // it switches over to the network
  if (!configure(addr, devKey)) {
    g_rxDevKey = nullptr;
    resetNode(addr, devKey);  // leave it ready to pair again
    return setPair("failed", "the light paired but didn't take its settings. Reset it and try again"), void();
  }
  g_rxDevKey = nullptr;
  g_paired.addr = addr;
  g_paired.elements = elements;
  memcpy(g_paired.devKey, devKey, 16);
  char u[33];
  for (int j = 0; j < 16; j++) snprintf(u + 2 * j, 3, "%02x", g_beacons[best].uuid[j]);
  g_paired.uuid = u;
  g_pairedReady = true;
  setPair("done", "");
}

void runLine(const char *line) {
  char w[16] = {0};
  int a = 0;
  const int n = sscanf(line, "%15s %d", w, &a);
  const std::string cmd = w;
  if (cmd == "selftest") return selftest();
  if (cmd == "scan") {
    if (!takeAir()) return say("Couldn't get the radio\n"), void();
    scanBeacons(sidusScanMs(n >= 2, a));  // 1-30 s: no light is sent to while it listens
    giveAir();
    return;
  }
  say("sidus commands: selftest, scan [seconds]\n");
}

void task(void *) {
  Job j;
  for (;;) {
    if (xQueueReceive(g_jobs, &j, portMAX_DELAY) != pdTRUE) continue;
    g_busy = true;
    if (j.kind == JobKind::Line) {
      runLine(j.line);
    } else if (!takeAir()) {
      say("Couldn't get the radio\n");
      if (j.kind == JobKind::Pair) setPair("failed", "the radio was busy");
      if (j.kind == JobKind::Reset) noteReset(j.addr, ResetState::NoAnswer);
    } else {
      if (j.kind == JobKind::Pair) {
        pair(j.addr);
      } else if (j.kind == JobKind::Battery) {
        readBattery(j.addr);
      } else {
        const bool ok = resetNode(j.addr, j.devKey);
        noteReset(j.addr, ok ? ResetState::Done : ResetState::NoAnswer);
        say("Reset light %04x: %s\n", j.addr, ok ? "done" : "no answer");
      }
      giveAir();
    }
    g_busy = false;
  }
}

class Encoder : public SidusEncoder {
 public:
  size_t encode(uint16_t dst, const uint8_t payload[sidus::kPayload], uint8_t adv[31]) override {
    // (g_spent: the keys or the address came from elsewhere and the count isn't this board's.
    // Nothing is sent until main.cpp has moved it to a fresh address, a second later at most; it
    // used to send with its own count meanwhile, which lights that had heard a higher one ignored,
    // or which left them ignoring the address's real owner.)
    if (!net().have || g_spent) return 0;
    uint8_t acc[1 + sidus::kPayload];
    acc[0] = sidus::kOpcode;
    memcpy(acc + 1, payload, sidus::kPayload);
    const uint32_t seq = nextSeq();
    if (!seq) return 0;  // none is safe to use yet (A-138): the driver holds a moment and tries again
    return mesh::accessAdv(net(), kTtl, seq, ownAddr(), dst, acc, sizeof(acc), adv);
  }
} g_encoder;

}  // namespace

void begin(Advertiser &adv) {
  g_adv = &adv;
  g_outLock = xSemaphoreCreateMutex();
  g_pairLock = xSemaphoreCreateMutex();
  g_jobs = xQueueCreate(4, sizeof(Job));
  hci::onReport2(onReport);
  loadSeq();
  // (the task and its report queue start with the first job: O-02)
}

namespace {
// The keys just went in: what they mean for this board's address and count
void afterKeys() {
  if (!g_adv) return;  // not started (what this board last sent with isn't read yet)
  const mesh::KeySet &k = g_keys.current();
  const uint32_t fp = fingerprint(k);
  switch (sidusAddrState(g_fpKnown, g_fp, fp)) {
    case SidusAddr::RecordAsOwn: saveFp(fp); break;
    case SidusAddr::Own: g_spent = false; break;
    case SidusAddr::Forget: saveFp(0), g_spent = false; break;
    case SidusAddr::Move: g_spent = true; break;  // main.cpp takes a fresh address
  }
  if (fp && !g_spent) noteSent(k, k.addr);
}
}  // namespace

void setKeys(const NodeConfig &cfg) {
  if (g_keys.set(keysOf(cfg), g_busy)) afterKeys();
  else say("Sidus keys: a job is using the old ones; the new ones go in when it ends\n");
}

void sentFrom(std::vector<uint16_t> &out) { g_sent.addTo(out); }

bool addressSpent() { return net().have && (g_spent || sidusSeqSpent(g_seq.next)); }

void startAddress(const NodeConfig &cfg, bool fromOne) {
  if (fromOne) {
    portENTER_CRITICAL(&g_seqMux);
    g_seq.restart(1);
    portEXIT_CRITICAL(&g_seqMux);
  }
  // The address first, then the count: a power cut between the two leaves a count that is too
  // high for the new address (harmless), never one that starts over on the old
  const mesh::KeySet k = keysOf(cfg);
  saveFp(fingerprint(k));
  noteSent(k, k.addr);
  portENTER_CRITICAL(&g_seqMux);
  const uint32_t upTo = g_seq.next + mesh::SeqAlloc::kBlock;
  portEXIT_CRITICAL(&g_seqMux);
  const bool ok = saveSeq(upTo);
  portENTER_CRITICAL(&g_seqMux);
  g_seq.stored(upTo, ok, millis());
  portEXIT_CRITICAL(&g_seqMux);
  g_spent = false;
}

uint32_t sequence() { return g_seq.next; }
uint32_t sequenceStoreFails() { return g_seq.fails; }

SidusEncoder &encoder() { return g_encoder; }

bool loop() {
  // Keys that came while a job had the old ones (A-80)
  if (g_keys.pending() && !g_busy && g_keys.apply(false)) {
    afterKeys();
    say("Sidus keys: the new ones are in\n");
  }
  storeSeqIfDue();  // (O-18: the count ahead, between messages)
  return g_air.loop([] { g_adv->stop(); });
}

void onAirBack(void (*fn)()) { g_airBack = fn; }

// The task that runs the jobs (pairing, battery reads, resets, the self-test) and its queue of
// scan reports start with the first job: a node with no Aputure light never pays for them (O-02:
// 12 KB of stack and 1.3 KB of queue on every node). Its stack's low-water mark is in the status
// (aputure.taskStackFree) so it can be sized from a real reading.
TaskHandle_t g_task = nullptr;
constexpr uint32_t kTaskStack = 12288;

static bool startTask() {
  if (g_task) return true;
  if (!g_rx) g_rx = xQueueCreate(32, sizeof(Rx));
  if (!g_rx) return false;
  if (xTaskCreatePinnedToCore(task, "sidus", kTaskStack, nullptr, 1, &g_task, 1) != pdPASS) return g_task = nullptr, false;
  return true;
}

static bool queueJob(const Job &j) { return g_jobs && startTask() && xQueueSend(g_jobs, &j, 0) == pdTRUE; }

int taskStackFree() { return g_task ? static_cast<int>(uxTaskGetStackHighWaterMark(g_task)) : -1; }

bool startPairing(uint16_t addr) {
  if (!g_jobs) return false;  // Bluetooth is off
  if (g_busy || (g_jobs && uxQueueMessagesWaiting(g_jobs))) return false;
  Job j{};
  j.kind = JobKind::Pair;
  j.addr = addr;
  setPair("scanning", "starting");
  return queueJob(j);
}

void pairStatus(std::string &state, std::string &msg) {
  // Bluetooth didn't start (begin() never ran): no lock to take. Taking a null one asserted, so
  // every status poll restarted the node (A-82).
  if (!g_pairLock) {
    state = "idle", msg = "Bluetooth is off: it didn't start. Restart the node.";
    return;
  }
  if (xSemaphoreTake(g_pairLock, pdMS_TO_TICKS(50)) == pdTRUE) {
    state = g_pairState;
    msg = g_pairMsg;
    xSemaphoreGive(g_pairLock);
  }
}

bool takePaired(Paired &out) {
  if (!g_pairedReady) return false;
  out = g_paired;
  g_pairedReady = false;
  return true;
}

bool resetLight(uint16_t addr, const uint8_t devKey[16]) {
  Job j{};
  j.kind = JobKind::Reset;
  j.addr = addr;
  memcpy(j.devKey, devKey, 16);
  if (!queueJob(j)) return false;
  noteReset(addr, ResetState::Resetting);
  return true;
}

ResetState resetState(uint16_t addr) {
  ResetState st = ResetState::None;
  portENTER_CRITICAL(&g_resetMux);
  for (const ResetSeen &r : g_resets)
    if (r.addr == addr) st = static_cast<ResetState>(r.state);
  portEXIT_CRITICAL(&g_resetMux);
  return st;
}

void forgetReset(uint16_t addr) {
  portENTER_CRITICAL(&g_resetMux);
  for (ResetSeen &r : g_resets)
    if (r.addr == addr) r.addr = 0, r.state = 0;
  portEXIT_CRITICAL(&g_resetMux);
}

bool legacyLight(Paired &out, uint8_t netKey[16], uint8_t appKey[16]) {
  Preferences p;
  if (!p.begin("sidus", true)) return false;
  const bool have = p.getBool("have", false);
  if (have) {
    p.getBytes("net", netKey, 16);
    p.getBytes("app", appKey, 16);
    p.getBytes("dev", out.devKey, 16);
    out.addr = p.getUShort("node", 0);
    out.elements = p.getUChar("elems", 1);
    out.uuid.clear();
  }
  p.end();
  return have && out.addr;
}

void clearLegacy() {
  Preferences p;
  if (!p.begin("sidus", false)) return;
  p.remove("have");
  p.remove("net");
  p.remove("app");
  p.remove("dev");
  p.remove("node");
  p.remove("elems");
  p.end();
}

bool command(const std::string &line) {
  if (line.rfind("sidus", 0) != 0) return false;
  Job j{};
  j.kind = JobKind::Line;
  const std::string rest = line.size() > 6 ? line.substr(6) : "help";
  snprintf(j.line, sizeof(j.line), "%s", rest.c_str());
  if (!queueJob(j)) say("sidus: busy\n");
  return true;
}

bool keysLoaded() { return net().have; }

bool busy() { return g_busy || (g_jobs && uxQueueMessagesWaiting(g_jobs)); }

bool askBattery(uint16_t addr) {
  if (!net().have || busy()) return false;
  Job j{};
  j.kind = JobKind::Battery;
  j.addr = addr;
  return queueJob(j);
}

void setOutputWaiting(bool on) { g_outputWaiting = on; }

uint8_t batteryMisses(uint16_t addr) {
  uint8_t n = 0;
  portENTER_CRITICAL(&g_battMux);
  for (const BatteryMiss &m : g_battMiss)
    if (m.addr == addr) n = m.n;
  portEXIT_CRITICAL(&g_battMux);
  return n;
}

bool battery(uint16_t addr, sidus::Battery &out, uint32_t &ageMs) {
  bool ok = false;
  portENTER_CRITICAL(&g_battMux);
  const uint32_t now = millis();
  for (BatterySeen &s : g_batteries) {
    if (s.addr != addr || !s.atMs) continue;
    if (now - s.atMs > kBatteryFreshMs) {  // too old to show: the slot is free again
      s = BatterySeen();
      continue;
    }
    out = s.b, ageMs = now - s.atMs, ok = true;
  }
  portEXIT_CRITICAL(&g_battMux);
  return ok;
}

size_t outputSize() {
  size_t n = 0;
  if (g_outLock && xSemaphoreTake(g_outLock, pdMS_TO_TICKS(100)) == pdTRUE) {
    n = g_out.size();
    xSemaphoreGive(g_outLock);
  }
  return n;
}

size_t outputPiece(size_t from, char *dst, size_t cap) {
  size_t n = 0;
  if (g_outLock && xSemaphoreTake(g_outLock, pdMS_TO_TICKS(100)) == pdTRUE) {
    for (; n < cap && from + n < g_out.size(); n++) dst[n] = g_out[from + n];
    xSemaphoreGive(g_outLock);
  }
  return n;
}

}  // namespace sidus_mesh
}  // namespace aether
