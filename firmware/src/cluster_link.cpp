#include "cluster_link.h"

#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_mac.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <mbedtls/ccm.h>

#include <algorithm>
#include <cstring>

namespace aether {
namespace cluster_link {

namespace {

constexpr uint32_t kCheckMs = 2000;      // look for a local change to the shared data this often
constexpr uint32_t kCounterBlock = 1024;  // frame counters stored ahead, so a restart never reuses one

class CcmCrypto : public cluster::Crypto {
 public:
  CcmCrypto() { mbedtls_ccm_init(&ctx_); }
  void setKey(const uint8_t key[16]) {
    mbedtls_ccm_free(&ctx_);
    mbedtls_ccm_init(&ctx_);
    ok_ = mbedtls_ccm_setkey(&ctx_, MBEDTLS_CIPHER_ID_AES, key, 128) == 0;
  }
  bool seal(const uint8_t nonce[13], const uint8_t *in, size_t n, uint8_t *out) override {
    return ok_ && mbedtls_ccm_encrypt_and_tag(&ctx_, n, nonce, 13, nullptr, 0, in, out, out + n, cluster::kTag) == 0;
  }
  bool open(const uint8_t nonce[13], const uint8_t *in, size_t n, uint8_t *out) override {
    if (!ok_ || n < cluster::kTag) return false;
    const size_t m = n - cluster::kTag;
    return mbedtls_ccm_auth_decrypt(&ctx_, m, nonce, 13, nullptr, 0, in, out, in + m, cluster::kTag) == 0;
  }

 private:
  mbedtls_ccm_context ctx_;
  bool ok_ = false;
};

const uint8_t kBroadcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

class NowRadio : public cluster::Radio {
 public:
  bool up = false;
  bool send(const uint8_t *frame, size_t n) override {
    return up && esp_now_send(kBroadcast, frame, n) == ESP_OK;
  }
};

struct RxFrame {
  uint8_t mac[6];
  uint8_t len;
  uint8_t data[cluster::kMaxFrame];
};

Hooks g_h;
CcmCrypto g_crypto;
NowRadio g_radio;
cluster::Core *g_core = nullptr;
QueueHandle_t g_rx = nullptr;
Preferences g_prefs;
bool g_prefsOpen = false;
uint32_t g_counterMark = 0;  // counters below this may have been used
uint32_t g_lastHash = 0;
uint32_t g_lastCheckMs = 0;
uint64_t g_selfId = 0;

void onRecv(const uint8_t *mac, const uint8_t *data, int len) {
  if (!g_rx || len < static_cast<int>(cluster::kHeader + cluster::kTag) || len > static_cast<int>(cluster::kMaxFrame) ||
      data[0] != cluster::kMagic0 || data[1] != cluster::kMagic1)
    return;
  RxFrame f;
  memcpy(f.mac, mac, 6);
  f.len = static_cast<uint8_t>(len);
  memcpy(f.data, data, len);
  xQueueSend(g_rx, &f, 0);  // full: dropped, the senders repeat themselves
}

std::string buildBlob() {
  const std::string c = sharedConfigJson(*g_h.cfg);
  return std::to_string(c.size()) + "\n" + c + showToJson(*g_h.show);
}

void saveVersion() {
  if (!g_prefsOpen) return;
  const cluster::Version &v = g_core->version();
  g_prefs.putUInt("vc", v.counter);
  g_prefs.putULong64("vo", v.origin);
  g_prefs.putUInt("vh", g_lastHash);
}

void saveCounter() {
  if (!g_prefsOpen) return;
  g_counterMark = g_core->counter() + kCounterBlock;
  g_prefs.putUInt("ctr", g_counterMark);
}

bool startRadio() {
  if (g_radio.up) return true;
  // ESP-NOW sends from the station interface: make sure it's on (it may be access point only)
  if (WiFi.getMode() == WIFI_AP) WiFi.mode(WIFI_AP_STA);
  if (WiFi.getMode() == WIFI_OFF) WiFi.mode(WIFI_STA);
  if (esp_now_init() != ESP_OK) return false;
  esp_now_register_recv_cb(onRecv);
  esp_now_peer_info_t p = {};
  memcpy(p.peer_addr, kBroadcast, 6);
  p.channel = 0;  // whatever channel the Wi-Fi is on
  p.ifidx = WIFI_IF_STA;
  p.encrypt = false;  // sealed by us, with the cluster key
  if (!esp_now_is_peer_exist(kBroadcast) && esp_now_add_peer(&p) != ESP_OK) return false;
  g_radio.up = true;
  return true;
}

// Applies a version another member sent
void applyReceived(const cluster::Version &v, const std::string &blob) {
  const size_t nl = blob.find('\n');
  const size_t n = nl == std::string::npos ? 0 : strtoul(blob.c_str(), nullptr, 10);
  bool ok = nl != std::string::npos && nl + 1 + n <= blob.size();
  std::string err = ok ? "" : "damaged";
  NodeConfig next = *g_h.cfg;
  Show show;
  if (ok) ok = applySharedConfigJson(blob.substr(nl + 1, n), next, err);
  if (ok) ok = showFromJson(blob.substr(nl + 1 + n), show, err);
  if (ok) {
    const bool inputs = networkChanged(*g_h.cfg, next);
    *g_h.cfg = next;
    *g_h.show = show;
    g_h.log->printf("Cluster: took settings and show version %lu from %012llx\n", (unsigned long)v.counter,
                    (unsigned long long)v.origin);
    g_h.applied(inputs);
  } else {
    // Keep ours, but take the version so we don't ask again and again
    g_h.log->printf("WARN cluster: couldn't apply version %lu (%s); keeping this node's settings\n",
                    (unsigned long)v.counter, err.c_str());
  }
  const std::string ours = buildBlob();
  g_lastHash = cluster::hash(ours);
  g_core->setShared(v, ours);
  saveVersion();
}

// Our Sidus address is another member's (it has the lower ID): take the lowest free one
void moveSidusAddress() {
  NodeConfig &c = *g_h.cfg;
  for (uint16_t a = 1; a <= 0xFF; a++) {
    bool used = false;
    for (const cluster::Member &m : g_core->members()) used = used || m.sidusAddr == a;
    for (const FixtureConfig &f : c.fixtures) used = used || (f.aputure && f.meshAddr <= a && a < f.meshAddr + f.elements);
    if (used) continue;
    g_h.log->printf("Cluster: Sidus address %u is another node's, this node now uses %u\n", c.sidusAddr, a);
    c.sidusAddr = a;
    reconfigure();
    g_h.sidusMoved();
    return;
  }
}

}  // namespace

void begin(const Hooks &h) {
  g_h = h;
  static cluster::Core core(g_radio, g_crypto, *h.clock);
  g_core = &core;
  g_rx = xQueueCreate(24, sizeof(RxFrame));
  g_prefsOpen = g_prefs.begin("cluster", false);
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  g_selfId = cluster::macId(mac);
  const uint32_t ctr = g_prefsOpen ? g_prefs.getUInt("ctr", 1) : 1;
  g_core->setCounter(ctr ? ctr : 1);
  saveCounter();
  // The version we hold. If the shared data changed since it was stored (a restore while the
  // node was off, say), the first check finds it changed, once the other members have been heard
  // so the new version goes above theirs.
  const std::string blob = buildBlob();
  cluster::Version v;
  g_lastHash = cluster::hash(blob);
  if (g_prefsOpen && g_prefs.isKey("vh")) {
    g_lastHash = g_prefs.getUInt("vh", 0);
    v.counter = g_prefs.getUInt("vc", 0);
    v.origin = g_prefs.getULong64("vo", 0);
  }
  g_core->setShared(v, blob);
  g_lastCheckMs = h.clock->millis();
  reconfigure();
}

void reconfigure() {
  if (!g_core) return;  // not started yet
  const NodeConfig &c = *g_h.cfg;
  g_core->setSelf(g_selfId, c.name, c.clusterPriority, c.sidusAddr);
  const bool on = !c.clusterName.empty();
  if (on) {
    g_crypto.setKey(c.clusterKey);
    if (!startRadio()) g_h.log->write("WARN cluster: couldn't start ESP-NOW\n");
  }
  g_core->setActive(on && g_radio.up);
}

void created() {
  const std::string blob = buildBlob();
  g_lastHash = cluster::hash(blob);
  g_core->localChange(blob);
  saveVersion();
}

void joined() {
  const std::string blob = buildBlob();
  g_lastHash = cluster::hash(blob);
  g_core->setShared(cluster::Version(), blob);  // the oldest there is: any member's is newer
  saveVersion();
}

void loop() {
  if (!g_core) return;
  RxFrame f;
  for (int i = 0; i < 16 && xQueueReceive(g_rx, &f, 0) == pdTRUE; i++) {
    if (g_core->active()) g_core->onFrame(f.mac, f.data, f.len, 0);
  }
  if (!g_core->active()) return;
  const uint32_t now = g_h.clock->millis();
  // With no Wi-Fi network joined (an Ethernet node with no access point), sit on the cluster's channel
  static uint32_t lastChan = 0;
  if (now - lastChan >= 5000) {
    lastChan = now;
    if (WiFi.getMode() == WIFI_AP) WiFi.mode(WIFI_AP_STA);
    if (WiFi.status() != WL_CONNECTED && !(WiFi.getMode() & WIFI_MODE_AP) && wifiChannel() != g_h.cfg->clusterChannel)
      esp_wifi_set_channel(g_h.cfg->clusterChannel, WIFI_SECOND_CHAN_NONE);
  }
  cluster::Version v;
  std::string blob;
  if (g_core->takeReceived(v, blob)) {
    applyReceived(v, blob);
  } else if (now - g_lastCheckMs >= kCheckMs) {
    g_lastCheckMs = now;
    const std::string mine = buildBlob();
    const uint32_t h = cluster::hash(mine);
    if (h != g_lastHash) {
      g_lastHash = h;
      g_core->localChange(mine);
      saveVersion();
    }
  }
  if (g_core->sidusClash()) moveSidusAddress();
  g_core->tick();
  if (g_core->counter() + 64 >= g_counterMark) saveCounter();
}

const cluster::Core &core() { return *g_core; }

uint8_t wifiChannel() {
  uint8_t ch = 1;
  wifi_second_chan_t second;
  if (esp_wifi_get_channel(&ch, &second) != ESP_OK) ch = 1;
  return ch;
}

uint64_t selfId() { return g_selfId; }

}  // namespace cluster_link
}  // namespace aether
