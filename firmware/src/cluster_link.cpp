#include "cluster_link.h"

#include "aether/save_timer.h"
#include "aether/by_light.h"
#include "aether/cluster_net.h"
#include "aether/cluster_show.h"
#include "aether/board_marker.h"
#include "aether/fw_link.h"
#include "aether/version.h"

#include <Arduino.h>
#include <Preferences.h>
#include <Update.h>
#include <WiFi.h>
#include <lwip/sockets.h>  // (after WiFi.h: its IPAddress and lwIP share names)
#include <esp_mac.h>
#include <esp_now.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_task_wdt.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/message_buffer.h>

#include "diag.h"
#include "ota_guard.h"
#include <esp_random.h>
#include <mbedtls/ccm.h>
#include <mbedtls/ecdh.h>
#include <mbedtls/sha256.h>

#include <time.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <new>
#include <utility>
#include <vector>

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
  uint32_t random32() override { return esp_random(); }

 private:
  mbedtls_ccm_context ctx_;
  bool ok_ = false;
};

const uint8_t kBroadcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

// Adopting: Curve25519, SHA-256 and AES-128-CCM (16-byte tag) from mbedtls
int fillRandom(void *, unsigned char *b, size_t n) {
  esp_fill_random(b, n);
  return 0;
}

class AdoptCrypto : public adopt::Crypto {
 public:
  void random(uint8_t *o, size_t n) override { esp_fill_random(o, n); }
  bool keyPair(uint8_t priv[32], uint8_t pub[32]) override {
    mbedtls_ecp_group g;
    mbedtls_mpi d;
    mbedtls_ecp_point q;
    mbedtls_ecp_group_init(&g), mbedtls_mpi_init(&d), mbedtls_ecp_point_init(&q);
    const bool ok = mbedtls_ecp_group_load(&g, MBEDTLS_ECP_DP_CURVE25519) == 0 &&
                    mbedtls_ecdh_gen_public(&g, &d, &q, fillRandom, nullptr) == 0 &&
                    mbedtls_mpi_write_binary_le(&d, priv, 32) == 0 && mbedtls_mpi_write_binary_le(&q.X, pub, 32) == 0;
    mbedtls_ecp_group_free(&g), mbedtls_mpi_free(&d), mbedtls_ecp_point_free(&q);
    return ok;
  }
  bool shared(const uint8_t priv[32], const uint8_t peer[32], uint8_t out[32]) override {
    mbedtls_ecp_group g;
    mbedtls_mpi d, z;
    mbedtls_ecp_point p;
    mbedtls_ecp_group_init(&g), mbedtls_mpi_init(&d), mbedtls_mpi_init(&z), mbedtls_ecp_point_init(&p);
    bool ok = mbedtls_ecp_group_load(&g, MBEDTLS_ECP_DP_CURVE25519) == 0 && mbedtls_mpi_read_binary_le(&d, priv, 32) == 0 &&
              mbedtls_mpi_read_binary_le(&p.X, peer, 32) == 0 && mbedtls_mpi_lset(&p.Z, 1) == 0 &&
              mbedtls_ecp_check_pubkey(&g, &p) == 0 && mbedtls_ecdh_compute_shared(&g, &z, &p, &d, fillRandom, nullptr) == 0 &&
              mbedtls_mpi_write_binary_le(&z, out, 32) == 0;
    if (ok) {  // an all-zero secret means a bad public key
      uint8_t any = 0;
      for (int i = 0; i < 32; i++) any |= out[i];
      ok = any != 0;
    }
    mbedtls_ecp_group_free(&g), mbedtls_mpi_free(&d), mbedtls_mpi_free(&z), mbedtls_ecp_point_free(&p);
    return ok;
  }
  void sha256(const uint8_t *in, size_t n, uint8_t out[32]) override { mbedtls_sha256_ret(in, n, out, 0); }
  bool seal(const uint8_t key[16], const uint8_t nonce[adopt::kNonce], const uint8_t *in, size_t n, uint8_t *out) override {
    mbedtls_ccm_context c;
    mbedtls_ccm_init(&c);
    const bool ok = mbedtls_ccm_setkey(&c, MBEDTLS_CIPHER_ID_AES, key, 128) == 0 &&
                    mbedtls_ccm_encrypt_and_tag(&c, n, nonce, adopt::kNonce, nullptr, 0, in, out, out + n, adopt::kTag) == 0;
    mbedtls_ccm_free(&c);
    return ok;
  }
  bool open(const uint8_t key[16], const uint8_t nonce[adopt::kNonce], const uint8_t *in, size_t n, uint8_t *out) override {
    if (n < adopt::kTag) return false;
    const size_t m = n - adopt::kTag;
    mbedtls_ccm_context c;
    mbedtls_ccm_init(&c);
    const bool ok = mbedtls_ccm_setkey(&c, MBEDTLS_CIPHER_ID_AES, key, 128) == 0 &&
                    mbedtls_ccm_auth_decrypt(&c, m, nonce, adopt::kNonce, nullptr, 0, in, out, in + m, adopt::kTag) == 0;
    mbedtls_ccm_free(&c);
    return ok;
  }
};

bool netSend(const uint8_t *frame, size_t n);  // the same frame over the network (cluster_net.h)

class NowRadio : public cluster::Radio {
 public:
  bool up = false;
  bool send(const uint8_t *frame, size_t n) override {
    const bool radio = up && esp_now_send(kBroadcast, frame, n) == ESP_OK;
    const bool net = netSend(frame, n);
    return radio || net;
  }
};

struct RxFrame {
  uint8_t mac[6];
  uint8_t len;
  int8_t rssi = 0;  // ESP-NOW doesn't give it here (0 = unknown)
  uint8_t data[cluster::kMaxFrame];
};

Hooks g_h;
CcmCrypto g_crypto;
NowRadio g_radio;
// Adopting shares the radio (its frames aren't sealed with the cluster key)
class AdoptRadio : public adopt::Radio {
 public:
  bool send(const uint8_t *frame, size_t n) override { return g_radio.up && esp_now_send(kBroadcast, frame, n) == ESP_OK; }
};
AdoptRadio g_adoptRadio;
AdoptCrypto g_adoptCrypto;
adopt::NewNode *g_new = nullptr;
adopt::Scout *g_scout = nullptr;
cluster::Core *g_core = nullptr;
// Frames from the radio for loop(), each its sender and its bytes, in 2 KB (O-15: a queue of 24
// full-size frames held 6.2 KB for good, where most frames are short Hellos). One writer, the
// radio's callback; one reader, loop(). Full: the frame is dropped (counted), the senders repeat.
MessageBufferHandle_t g_rx = nullptr;
constexpr size_t kRxBytes = 2048;
volatile uint32_t g_rxDropped = 0;
Preferences g_prefs;
bool g_prefsOpen = false;
uint32_t g_counterMark = 0;  // counters below this may have been used
uint32_t g_lastHash = 0;
RecheckGate g_recheck;  // when ours is written out to compare (O-03)
uint32_t g_lastCheckMs = 0;
uint64_t g_selfId = 0;

// ---- the cluster link over the network (0.36.0, see aether/cluster_net.h) ------------------------
uint8_t g_selfMac[6] = {0};
int g_sock = -1;
cluster_net::Dedupe g_dedupe;
cluster_net::Peers g_netPeers;
std::vector<uint32_t> g_cfgPeers;  // the clusterPeers setting
uint32_t g_netIn = 0, g_netOut = 0;

bool netStart() {
  if (g_sock >= 0) return true;
  const int s = lwip_socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s < 0) return false;
  int yes = 1;
  lwip_setsockopt(s, SOL_SOCKET, SO_BROADCAST, &yes, sizeof yes);
  lwip_setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
  sockaddr_in a = {};
  a.sin_family = AF_INET;
  a.sin_port = htons(cluster_net::kPort);
  a.sin_addr.s_addr = htonl(INADDR_ANY);
  if (lwip_bind(s, reinterpret_cast<sockaddr *>(&a), sizeof a) < 0) {
    lwip_close(s);
    return false;
  }
  g_sock = s;
  return true;
}

void netSendTo(uint32_t ip, const uint8_t *pkt, size_t n) {  // ip: first octet in the top byte
  sockaddr_in a = {};
  a.sin_family = AF_INET;
  a.sin_port = htons(cluster_net::kPort);
  a.sin_addr.s_addr = htonl(ip);
  if (lwip_sendto(g_sock, pkt, n, MSG_DONTWAIT, reinterpret_cast<sockaddr *>(&a), sizeof a) > 0) g_netOut++;
}

bool netSend(const uint8_t *frame, size_t n) {
  if (g_sock < 0 || n > cluster::kMaxFrame || !g_core || !(g_h.onNetwork && g_h.onNetwork())) return false;
  uint8_t pkt[cluster_net::kPrefix + cluster::kMaxFrame];
  const size_t len = cluster_net::wrap(g_selfMac, frame, n, pkt);
  // A broadcast, and each member we know the address of. Every frame is broadcast (0.36.1): a
  // campus network that keeps its Wi-Fi clients apart passed the broadcasts but not one packet
  // sent from node to node, so a member heard the leader's Hellos and never the show it asked
  // for. The direct copies are for a network that doesn't pass broadcasts between its access
  // points (the clusterPeers setting); a frame that arrives both ways is taken once.
  const uint32_t self = g_h.ip ? g_h.ip() : 0;
  uint32_t sent[3 * cluster_net::kMaxPeers + 8];
  size_t ns = 0;
  auto to = [&](uint32_t ip) {
    if (!ip || ip == self || ns >= sizeof sent / sizeof sent[0]) return;
    for (size_t i = 0; i < ns; i++)
      if (sent[i] == ip) return;
    sent[ns++] = ip;
    netSendTo(ip, pkt, len);
  };
  for (const cluster::Member &m : g_core->members()) to(m.ip);
  for (uint32_t ip : g_netPeers.live(g_h.clock->millis())) to(ip);
  for (uint32_t ip : g_cfgPeers) to(ip);
  netSendTo(0xFFFFFFFFu, pkt, len);
  return true;
}

// A cluster frame from either path, sender first. A copy of one already taken is dropped (it came
// the other way too), before the core counts it as a replay.
void takeFrame(const uint8_t mac[6], const uint8_t *data, size_t len, int rssi) {
  if (len >= cluster::kHeader) {
    uint32_t ctr;
    memcpy(&ctr, data + 4, 4);
    if (g_dedupe.seen(cluster::macId(mac), ctr, data[3])) return;
  }
  g_core->onFrame(mac, data, len, rssi);
}

// Frames that came over the network (loop() only)
void netPoll() {
  if (g_sock < 0) return;
  uint8_t pkt[cluster_net::kPrefix + cluster::kMaxFrame + 1];
  for (int i = 0; i < 16; i++) {
    sockaddr_in from = {};
    socklen_t fl = sizeof from;
    const int r = lwip_recvfrom(g_sock, pkt, sizeof pkt, MSG_DONTWAIT, reinterpret_cast<sockaddr *>(&from), &fl);
    if (r <= 0) break;
    const uint8_t *mac, *f;
    size_t n;
    if (!cluster_net::unwrap(pkt, static_cast<size_t>(r), cluster::kMaxFrame, mac, f, n)) continue;
    if (memcmp(mac, g_selfMac, 6) == 0) continue;  // our own broadcast
    if (f[0] != cluster::kMagic0 || f[1] != cluster::kMagic1) continue;  // cluster frames only
    if (!g_core->active() || n < cluster::kHeader + cluster::kTag) continue;
    g_netPeers.heard(ntohl(from.sin_addr.s_addr), g_h.clock->millis());
    g_netIn++;
    takeFrame(mac, f, n, 0);
  }
}

// ---- release 2: the leader runs the show ----------------------------------------------------------
// Before this node may lead or send: 3 s after it first hears another member (to hear the rest),
// or 10 s when it hears nobody. It starts again when the radio changes channel (the Wi-Fi joined
// a network), since until then it can't hear members that are on that network's channel. So a
// node that's starting doesn't drive the lights, or run commands, as a leader of one.
constexpr uint32_t kOutputEveryMs = 25;       // changed values to the members, at most this often
constexpr uint32_t kSnapshotEveryMs = 1000;   // every light again, its look, the show's state
constexpr uint32_t kLeaderQuietMs = 3000;     // a member stops sending when the leader goes quiet

using cluster::Role;
cluster::Settle g_settle;
bool g_wasActive = false, g_wasLeader = false;
uint8_t g_settleChannel = 0;
// From the leader: each light's look (before the masters), its show state and timing, for whoever
// leads next (and the members' pages); and each light's output
cluster::Carry g_carry;
ByLight<FixtureValues> g_live;  // by light ID, for the lights heard about (256 entries each before)
LightBits g_hasLive;
uint32_t g_leaderOutAt = 0;
// Leader: what went to the members last
ByLight<FixtureValues> g_sent;
LightBits g_sentValid;
uint32_t g_lastOutMs = 0, g_lastSnapMs = 0;
uint16_t g_maxSlot = 0;  // highest DMX slot the patch uses

struct FwdSource : cluster::Forward {  // member: a console source passed on to the leader
  SourceId id;
};
std::vector<FwdSource> g_fwd;
uint8_t g_nextTag = 0;
struct InSource {  // leader: a source a member passes on
  uint64_t from = 0;
  uint8_t tag = 0;
  SourceId id;
  char name[64] = {0};  // "<member>: <its name>", rewritten only when it changes (A-42)
  uint8_t slots[512];
};
std::vector<InSource> g_in;

Role roleNow(uint32_t now) {
  if (!g_core) return Role::Alone;
  return cluster::roleOf(*g_core, g_settle, now);
}

void startSettling(uint32_t now) { g_settle.start(now); }

uint64_t owner(const FixtureConfig &f) {
  return cluster::ownerOf(f.sentBy, g_selfId, g_settle.done(), *g_core, g_h.clock->millis());
}

bool sameValues(const FixtureValues &a, const FixtureValues &b) { return a == b; }

// Became the leader: carry on with the show the last leader had (aether/cluster_show.h)
void takeOver(uint32_t now) {
  const size_t n = cluster::takeOver(g_carry, now, *g_h.playback, *g_h.node);
  if (!n) return;
  if (g_carry.stateAt && g_h.setMaster) g_h.setMaster(g_carry.state.master, g_carry.state.blackout);
  g_h.log->printf("Cluster: this node leads now, carrying on with the show (%u lights)\n", (unsigned)n);
}

// Fire counts: the last sent (leader), its sends left, and whose counts a member heard
uint8_t g_fireSent[256] = {0};
uint8_t g_fireRepeat[256] = {0};
uint64_t g_fireLeader = 0;

void leaderSend(uint32_t now) {
  NodeCore &node = *g_h.node;
  const Patch &patch = node.patch();
  const Merger &m = node.merger();
  cluster::LightValue batch[cluster::kMaxOutputEntries];
  size_t bn = 0;
  auto flush = [&](bool snap) {
    if (bn) g_core->sendOutput(snap, batch, bn);
    bn = 0;
  };
  const bool full = now - g_lastSnapMs >= kSnapshotEveryMs;
  if (!full && now - g_lastOutMs < kOutputEveryMs) return;
  g_lastOutMs = now;
  // Every light's output (after the masters and effects): the members send their own lights
  // these, and show them all on their pages. Changes only, and all of them once a second.
  for (const FixtureConfig &f : g_h.cfg->fixtures) {
    const int i = patch.indexOfLight(f.lightId);
    if (i < 0 || static_cast<size_t>(i) >= m.fixtureCount()) continue;
    const FixtureValues &v = node.output(static_cast<size_t>(i));  // glided, then masters
    // A new fire count goes in this send and the next two, so a lost frame doesn't lose it
    const uint8_t fc = node.fireCount(f.lightId);
    if (fc != g_fireSent[f.lightId]) g_fireSent[f.lightId] = fc, g_fireRepeat[f.lightId] = 3;
    const bool fireNow = g_fireRepeat[f.lightId] > 0;
    if (fireNow) g_fireRepeat[f.lightId]--;
    if (!full && !fireNow && g_sentValid[f.lightId] && sameValues(v, g_sent[f.lightId])) continue;
    g_sent[f.lightId] = v;
    g_sentValid[f.lightId] = true;
    batch[bn++] = cluster::LightValue{f.lightId, v, fc};
    if (bn == cluster::kMaxOutputEntries) flush(false);
  }
  flush(false);
  // Every light's look (before the masters): the members' pages edit from it, and whoever leads
  // next carries on with it. Changes, and all of them once a second.
  for (const FixtureConfig &f : g_h.cfg->fixtures) {
    const int i = patch.indexOfLight(f.lightId);
    if (i < 0 || static_cast<size_t>(i) >= m.fixtureCount()) continue;
    const FixtureValues &v = m.merged(static_cast<size_t>(i));
    // what was sent last: the leader keeps it where a member keeps the leader's (g_carry)
    if (!full && g_carry.hasSnap[f.lightId] && v == g_carry.snap[f.lightId]) continue;
    g_carry.snap[f.lightId] = v;
    g_carry.hasSnap[f.lightId] = true;
    batch[bn++] = cluster::LightValue{f.lightId, v};
    if (bn == cluster::kMaxOutputEntries) flush(true);
  }
  flush(true);
  if (!full) return;
  g_lastSnapMs = now;
  // What else the members' pages show of the show: it all lives here, on the leader
  g_core->sendState(cluster::stateOf(*g_h.playback, node, *g_h.cfg));
  g_core->sendTiming(cluster::timingOf(*g_h.playback));  // (A-61)
}

// Member: pass the console input on (each source when it changes, at most every kForwardEveryMs,
// and once a second anyway: cluster::Forward)
void forwardInput(uint32_t now) {
  for (size_t k = 0; k < g_fwd.size();) {
    FwdSource &s = g_fwd[k];
    if (now - s.heardMs > 10000) {  // gone quiet: the leader's merge times it out by itself
      g_fwd.erase(g_fwd.begin() + static_cast<long>(k));
      continue;
    }
    k++;
    if (!s.due(now)) continue;
    s.sent(now);
    cluster::InputMsg m;
    m.tag = s.tag;
    m.kind = s.kind;
    m.priority = s.priority;
    m.setName(s.name);
    m.total = s.n;
    const size_t cap = cluster::kMaxBody - cluster::kInputHead - m.nameLen();
    for (size_t off = 0; off < m.total; off += cap) {
      m.offset = static_cast<uint16_t>(off);
      m.slots = s.slots + off;
      m.n = std::min<size_t>(cap, m.total - off);
      g_core->sendInput(m);
    }
  }
}

void showLoop(uint32_t now) {
  const bool act = g_core->active();
  if (act && !g_wasActive) startSettling(now), g_settleChannel = wifiChannel();
  if (act && wifiChannel() != g_settleChannel) {  // on another channel: the members heard so far are gone
    g_settleChannel = wifiChannel();
    if (g_wasLeader || !g_settle.done()) g_h.log->printf("Cluster: radio now on channel %u, listening again\n", g_settleChannel);
    startSettling(now);
  }
  g_wasActive = act;
  const Role r = roleNow(now);
  g_core->setSettling(r == Role::Settling);  // the leader goes on sending to our lights meanwhile
  NodeCore &node = *g_h.node;
  node.setRemote(r == Role::Member || r == Role::Settling);
  const bool leaderFresh = now - g_leaderOutAt < kLeaderQuietMs;
  g_maxSlot = 0;
  for (const FixtureConfig &f : g_h.cfg->fixtures) {
    g_maxSlot = std::max<uint16_t>(g_maxSlot, f.address + footprint(f.personality) - 1);
    bool s = true;
    if (r == Role::Settling) s = false;
    else if (r == Role::Leader) s = owner(f) == g_selfId;
    else if (r == Role::Member) s = owner(f) == g_selfId && leaderFresh && g_hasLive[f.lightId];
    node.setSends(f.lightId, s);
  }
  if (r == Role::Leader && !g_wasLeader) {
    g_lastSnapMs = now - kSnapshotEveryMs;  // a new leader sends every look at once
    takeOver(now);
  }
  static Role last = Role::Alone;
  if (r != last) {
    static const char *const kName[] = {"left the cluster", "joining", "leading", "following"};
    const cluster::Member *lm = std::as_const(*g_core).member(g_core->leader());
    g_h.log->printf("Cluster: %s%s%s\n", kName[static_cast<int>(r)], r == Role::Member ? " " : "",
                    r == Role::Member && lm ? lm->name.c_str() : "");
    last = r;
  }
  if (r != Role::Leader) {
    g_sentValid.clear();
    if (g_in.capacity()) std::vector<InSource>().swap(g_in);  // (its memory back: only a leader uses it)
  }
  if (r != Role::Member && g_fwd.capacity()) std::vector<FwdSource>().swap(g_fwd);
  g_wasLeader = r == Role::Leader;
  if (r == Role::Leader) leaderSend(now);
  if (r == Role::Member) forwardInput(now);
}

void onOutput(bool fromLeader, bool snapshot, const cluster::LightValue *v, size_t n) {
  const uint32_t now = g_h.clock->millis();
  if (snapshot) {
    for (size_t i = 0; i < n; i++) g_carry.snap[v[i].lightId] = v[i].v, g_carry.hasSnap[v[i].lightId] = true;
    g_carry.snapAt = now;
    return;
  }
  if (!fromLeader) return;
  g_leaderOutAt = now;
  // A new leader's fire counts are its own: note them before any fires
  if (g_core->leader() != g_fireLeader) g_fireLeader = g_core->leader(), g_h.node->forgetFires();
  for (size_t i = 0; i < n; i++) {
    g_live[v[i].lightId] = v[i].v;
    g_hasLive[v[i].lightId] = true;
    g_h.node->setRemoteValue(v[i].lightId, v[i].v);
    g_h.node->setRemoteFire(v[i].lightId, v[i].fire);
  }
}

void onState(bool fromLeader, const cluster::ShowState &s) {
  if (!fromLeader) return;
  g_carry.state = s;
  g_carry.stateAt = g_h.clock->millis();
}

void onTiming(bool fromLeader, const cluster::Timing &t) {
  if (!fromLeader) return;
  g_carry.timing = t;
  g_carry.timingAt = g_h.clock->millis();
}

// Member: console input for our universe goes to the leader too
void onInputTap(const SourceId &id, SourceKind kind, const char *name, uint8_t prio, const uint8_t *slots, size_t n) {
  const uint32_t now = g_h.clock->millis();
  if (roleNow(now) != Role::Member || !g_maxSlot) return;
  FwdSource *s = nullptr;
  for (FwdSource &f : g_fwd)
    if (f.id == id) s = &f;
  if (!s) {
    if (g_fwd.size() >= 4) g_fwd.erase(g_fwd.begin());
    g_fwd.reserve(4);  // (once: no heap per source or packet after the first, A-42)
    g_fwd.emplace_back();
    s = &g_fwd.back();
    s->id = id;
    s->tag = g_nextTag++;
  }
  // (only a change goes at once: O-05)
  s->take(static_cast<uint8_t>(kind), prio, name, slots, std::min<size_t>(n, g_maxSlot), now);
}

// Leader: a member's console input, merged as if it had come here
void onInput(const cluster::InputMsg &m) {
  InSource *s = nullptr;
  for (InSource &x : g_in)
    if (x.from == m.from && x.tag == m.tag) s = &x;
  if (!s) {
    if (g_in.size() >= 6) g_in.erase(g_in.begin());
    g_in.reserve(6);  // (once: A-42)
    g_in.emplace_back();
    s = &g_in.back();
    s->from = m.from;
    s->tag = m.tag;
    memset(s->id.bytes, 0, sizeof(s->id.bytes));
    s->id.bytes[0] = 'C', s->id.bytes[1] = 'L';
    for (int k = 0; k < 6; k++) s->id.bytes[2 + k] = static_cast<uint8_t>(m.from >> (40 - 8 * k));
    s->id.bytes[8] = m.tag;
    memset(s->slots, 0, sizeof(s->slots));
  }
  const cluster::Member *mem = std::as_const(*g_core).member(m.from);
  char nm[sizeof(s->name)];
  snprintf(nm, sizeof nm, "%s: %s", mem ? mem->name.c_str() : "member", m.name);
  if (strcmp(nm, s->name) != 0) memcpy(s->name, nm, sizeof nm);
  memcpy(s->slots + m.offset, m.slots, m.n);
  if (m.offset + m.n < m.total) return;  // the rest follows in the next frame
  g_h.node->injectUniverse(s->id, static_cast<SourceKind>(m.kind), s->name, m.priority, s->slots, m.total);
}

volatile bool g_updating = false;
uint32_t g_updatingSinceMs = 0;

void onRecv(const uint8_t *mac, const uint8_t *data, int len) {
  if (!g_rx || g_updating || len < 4 || len > static_cast<int>(cluster::kMaxFrame) || data[0] != cluster::kMagic0 ||
      (data[1] != cluster::kMagic1 && data[1] != adopt::kMagic1))
    return;
  uint8_t m[6 + cluster::kMaxFrame];
  memcpy(m, mac, 6);
  memcpy(m + 6, data, len);
  if (!xMessageBufferSend(g_rx, m, 6 + static_cast<size_t>(len), 0)) g_rxDropped++;  // the senders repeat themselves
}

// What we hold has more in it than the version it came from (Sidus addresses only we knew were
// used): it goes out as a new version, so every member has them
bool g_more = false;
bool g_rebuild = false;  // the text of what we hold has to be written out again (there was no memory to): no publishing

// The shared settings and show as one text. "" if there wasn't the memory to write either out in
// full: nothing short is ever published.
uint32_t g_cfgHash = 0, g_showHash = 0;  // of each half of the last text written out (O-06)
std::string buildBlob() {
  const std::string c = sharedConfigJson(*g_h.cfg);
  if (c.empty()) return "";
  const std::string s = showToJson(*g_h.show);
  if (s.empty()) return "";
  g_cfgHash = cluster::hash(c);
  g_showHash = cluster::hash(s);
  const std::string head = std::to_string(c.size()) + "\n";
  // One block for the whole text, asked for where the answer can be "no" (see jsonTextOf)
  const size_t n = head.size() + c.size() + s.size();
  void *probe = malloc(n + 1);
  if (!probe) return "";
  free(probe);
  std::string out;
  out.reserve(n);
  out += head;
  out += c;
  out += s;
  return out;
}

// The firmware that wrote the stored hash (see begin())
uint32_t fwMark() { return cluster::hash(std::string(AETHER_FW_LABEL)); }

void saveVersion() {
  if (!g_prefsOpen) return;
  const cluster::Version &v = g_core->version();
  g_prefs.putUInt("vc", v.counter);
  g_prefs.putULong64("vo", v.origin);
  g_prefs.putUInt("vh", g_lastHash);
  g_prefs.putUInt("vw", fwMark());
}

// The version number and hash describe the settings and show this node holds, so they go to the
// flash only once those are there. They used to be stored at once, up to seconds (or a whole
// burst of edits) before the show was: a node that lost power in between came back with the old
// show under the new number, saw that it differed from the hash, and sent the old show to the
// whole cluster as the newest. Stored late, the same node comes back behind the others and takes
// theirs.
bool g_versionDue = false;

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

void addEvent(uint8_t level, const std::string &text);

// Applies a version another member sent (and takes the text: it's freed as soon as it's read).
// A version this node can't use is refused: it keeps its own settings, show AND version, so every
// page shows it out of step. (It used to take the version number anyway, so the cluster looked
// in step while this node ran something else, and could hand its own data out under that number.)
void applyReceived(const cluster::Version &v, std::string &blob) {
  // Which half changed (O-06): only that one is read, applied and saved
  const cluster::Halves halves = cluster::compareBlob(blob, g_cfgHash, g_showHash);
  bool ok = halves.ok;
  std::string err = ok ? "" : "damaged";
  if (ok && !cluster::roomToApply(blob.size(), ESP.getFreeHeap(), ESP.getMaxAllocHeap())) {
    ok = false;
    err = "not enough free memory for its " + std::to_string(blob.size() / 1024 + 1) + " KB";
  }
  if (ok) {
    g_core->dropBlob();  // ours is about to be replaced: its memory is needed for the new one
    NodeConfig next;
    Show show;
    bool more = false;
    if (halves.settings) {
      next = *g_h.cfg;
      ok = applySharedConfigJson(blob.substr(halves.cfgAt, halves.cfgLen), next, err, &more);
      if (ok && more) g_more = true;
    }
    if (ok && halves.show) ok = showFromJson(blob.data() + halves.showAt, halves.showLen, show, err);
    std::string().swap(blob);
    if (ok) {
      const bool inputs = halves.settings && networkChanged(*g_h.cfg, next);
      if (halves.settings) *g_h.cfg = std::move(next);
      if (halves.show) *g_h.show = std::move(show);
      g_h.log->printf("Cluster: took version %lu from %012llx (%s)\n", (unsigned long)v.counter, (unsigned long long)v.origin,
                      halves.settings && halves.show ? "settings and show" : halves.settings ? "settings" : halves.show ? "show" : "no change");
      if (halves.settings || halves.show) g_h.applied(halves.settings, halves.show, inputs);
      std::string ours = buildBlob();
      if (ours.empty()) {
        g_core->setVersion(v);
        g_rebuild = true;  // no memory to write it back out just now: the next check does
      } else {
        g_lastHash = cluster::hash(ours);
        g_core->setShared(v, std::move(ours));
      }
      g_versionDue = true;
      return;
    }
    std::string().swap(blob);
    std::string ours = buildBlob();  // ours again
    if (ours.empty()) g_rebuild = true;
    else g_core->setShared(g_core->version(), std::move(ours));
  }
  std::string().swap(blob);
  g_core->refuse(v);
  g_h.log->printf("WARN cluster: couldn't take version %lu (%s); keeping this node's settings and show\n",
                  (unsigned long)v.counter, err.c_str());
  addEvent(2, "This node couldn't take the cluster's newest settings and show (" + err + "). It keeps its own and is out of step with the others.");
}

// Our Sidus address is another member's (it has the lower ID): take the lowest free one
void moveSidusAddress() {
  // main.cpp picks it: an address nothing has sent from, and the count starts again there
  if (g_h.sidusMoved) g_h.sidusMoved();
}

// ---- node health: what happened to each member, and why ---------------------------------------
std::vector<Event> g_events;
constexpr size_t kMaxEvents = 24;
uint32_t g_eventCount = 0;  // every event so far: the page fetches the list when it moves (A-41)

void addEvent(uint8_t level, const std::string &text) {
  Event e;
  e.atMs = g_h.clock->millis();
  const time_t t = time(nullptr);
  e.at = t > 1700000000 ? static_cast<int64_t>(t) : 0;
  e.level = level;
  e.text = text;
  if (g_events.size() >= kMaxEvents) g_events.erase(g_events.begin());
  g_events.push_back(e);
  g_eventCount++;
  g_h.log->printf("%s%s\n", level ? "WARN " : "", text.c_str());
}

const char *linkText(cluster::Link l) {
  switch (l) {
    case cluster::Link::Wifi: return "Wi-Fi";
    case cluster::Link::Ethernet: return "Ethernet";
    case cluster::Link::AccessPoint: return "its own access point";
    default: return "no network";
  }
}

std::string ago(uint32_t ms) {
  const uint32_t s = ms / 1000;
  return s < 120 ? std::to_string(s) + " s" : std::to_string(s / 60) + " min";
}

struct Tracked {
  uint64_t id = 0;
  std::string name;
  bool alive = false;
  uint32_t lostAtMs = 0;
  uint32_t uptimeS = 0;  // its uptime when last heard: going back means it restarted
  bool pending = false;  // gone: why is decided a little later (is it still on the Wi-Fi?)
  cluster::Health health;
};
std::vector<Tracked> g_tracked;
constexpr uint32_t kDecideMs = 15000;  // a node's Wi-Fi heartbeat comes every 5 s
cluster::Link g_selfLink = cluster::Link::None;
bool g_selfLinkKnown = false;

// Once a second: who appeared, who went quiet, and what changed for each
void healthLoop(uint32_t now) {
  static uint32_t at = 0;
  if (now - at < 1000) return;
  at = now;
  // This node's own network
  if (g_h.health) {
    cluster::Health h = g_h.health(false);
    if (g_selfLinkKnown && h.link != g_selfLink) {
      if (g_selfLink == cluster::Link::Wifi && h.link != cluster::Link::Wifi)
        addEvent(1, "This node lost the Wi-Fi" + std::string(g_core->active() ? " (the cluster link carries on over ESP-NOW)" : ""));
      else if (h.link == cluster::Link::Wifi)
        addEvent(0, "This node joined the Wi-Fi");
      else if (h.link == cluster::Link::AccessPoint)
        addEvent(1, "This node opened its own access point");
    }
    g_selfLink = h.link, g_selfLinkKnown = true;
  }
  if (!g_core->active()) return;
  const uint32_t up = now;
  for (const cluster::Member &m : g_core->members()) {
    auto it = std::find_if(g_tracked.begin(), g_tracked.end(), [&](const Tracked &t) { return t.id == m.id; });
    if (it == g_tracked.end()) {
      if (g_tracked.size() >= cluster::kMaxMembers * 2) g_tracked.erase(g_tracked.begin());
      Tracked t;
      t.id = m.id, t.name = m.name, t.alive = true, t.health = m.health, t.uptimeS = m.uptimeS;
      g_tracked.push_back(t);
      if (up > 30000) addEvent(0, m.name + " joined the cluster link");  // not the ones found at start-up
      continue;
    }
    Tracked &t = *it;
    t.name = m.name;
    // Why it restarted, from its Hello: ": power on (it lost power)", ": crash (...)", or ""
    const int r = m.health.known ? m.health.resetReason : -1;
    const std::string why = r < 0 ? "" : std::string(": ") + diag::reasonText(r) +
                                             (r == 1 ? " (it lost power)" : diag::reasonIsCrash(r) ? " (see its page for the report)" : "");
    const uint8_t whyLevel = r >= 0 && (r == 1 || diag::reasonIsCrash(r)) ? 2 : 1;
    if (!t.alive && m.health.updating) {
      // Still updating (a hello from just before its restart): its restart is what comes next
      t.alive = true;
      t.pending = false;
    } else if (!t.alive) {
      // Back: did it restart while it was gone, or was it just out of reach?
      const uint32_t goneMs = now - t.lostAtMs;
      const bool restarted = m.uptimeS * 1000ull < goneMs + 15000ull;
      t.alive = true;
      t.pending = false;
      if (t.health.updating)
        addEvent(restarted ? 0 : 1, restarted ? m.name + " is back after " + ago(goneMs) + ", on its new firmware"
                                              : m.name + " is back after " + ago(goneMs) + ". Its update didn't finish: it kept its old firmware");
      else if (restarted)
        addEvent(whyLevel, m.name + " is back after " + ago(goneMs) + ". It restarted" + why);
      else
        addEvent(1, m.name + " is back after " + ago(goneMs) + ". It didn't restart: it was out of reach (range, or the radio was blocked)");
    } else if (m.uptimeS + 5 < t.uptimeS) {
      // Restarted faster than the member timeout (an update, a quick power blip): its uptime went back
      addEvent(t.health.updating ? 0 : whyLevel, t.health.updating ? m.name + " restarted onto its new firmware" : m.name + " restarted" + why);
    } else if (m.health.updating && !t.health.updating) {
      addEvent(0, m.name + " is installing new firmware: it goes quiet for up to a minute, then restarts");
    } else if (m.health.known && t.health.known && m.uptimeS >= 30) {
      // (not while it's still starting up: it joins its Wi-Fi a few seconds after it boots)
      if (t.health.link == cluster::Link::Wifi && m.health.link != cluster::Link::Wifi)
        addEvent(1, m.name + " lost the Wi-Fi (now on " + linkText(m.health.link) + "). It's still in the cluster over ESP-NOW");
      else if (t.health.link != cluster::Link::Wifi && m.health.link == cluster::Link::Wifi)
        addEvent(0, m.name + " joined the Wi-Fi");
      if (m.health.crashes > t.health.crashes) addEvent(2, m.name + " crashed and restarted (see its page for the report)");
    }
    t.health = m.health;
    t.uptimeS = m.uptimeS;
  }
  // Went quiet
  for (Tracked &t : g_tracked) {
    if (!t.alive || std::as_const(*g_core).member(t.id)) continue;
    t.alive = false;
    t.lostAtMs = now;
    // Updating: it said so. Otherwise wait a little: is it still heard on the Wi-Fi after it went?
    t.pending = !t.health.updating;
  }
  for (Tracked &t : g_tracked) {
    if (t.alive || !t.pending || now - t.lostAtMs < kDecideMs) continue;
    t.pending = false;
    const int wifi = g_h.wifiAgeS ? g_h.wifiAgeS(t.name) : -1;
    const uint32_t goneS = (now - t.lostAtMs) / 1000;
    if (wifi >= 0 && static_cast<uint32_t>(wifi) + 2 < goneS)
      addEvent(1, t.name + " dropped off the cluster link, but it's still on the Wi-Fi: its ESP-NOW radio isn't reaching this node (range, interference, or another channel)");
    else if (t.health.known && t.health.link != cluster::Link::Wifi && t.health.link != cluster::Link::Ethernet)
      addEvent(2, t.name + " went offline. It had no Wi-Fi already, so: it lost power, crashed, is stuck, or is out of range");
    else
      addEvent(2, t.name + " went offline on both the Wi-Fi and the cluster link: it lost power, crashed, is stuck, or is out of range");
  }
}

}  // namespace

// ---- pairing on another node (0.38.0) ----
// From here: the member we run pairing on. On it: the node that turned ours on.
constexpr uint32_t kRemotePairMs = 5 * 60 * 1000;  // as long as pairing mode lasts
constexpr uint32_t kRemoteQuietMs = 20000;         // a member's pairing goes off when it stops hearing the node
constexpr uint32_t kRemoteRetryMs = 10000;         // a start that failed is tried again after this
static RemotePairing g_rp;
static uint32_t g_rpSentMs = 0, g_rpUntilMs = 0;
static uint8_t g_rpOffLeft = 0;  // "off" is sent a few times
static uint64_t g_pairFrom = 0;
static uint64_t g_pairTriedFrom = 0;  // the last node we tried to start it for
static uint32_t g_pairFromMs = 0, g_pairTriedMs = 0;
static std::string g_pairWhy;

static void sendPairAsk(uint64_t to, bool on) {
  cluster::PairMsg m;
  m.on = on;
  m.ask = true;
  g_core->sendPair(to, m);
}

bool pairAt(uint64_t id, bool on) {
  if (!g_core || !g_core->active() || id == g_selfId || !static_cast<const cluster::Core *>(g_core)->member(id)) return false;
  const uint32_t now = g_h.clock->millis();
  if (on) {
    if (g_rp.id && g_rp.id != id && g_rp.wanted) sendPairAsk(g_rp.id, false);  // (one at a time)
    if (g_rp.id != id) g_rp = RemotePairing{};
    g_rp.id = id;
    g_rp.wanted = true;
    g_rpUntilMs = now + kRemotePairMs;
    g_rpOffLeft = 0;
  } else if (g_rp.id == id) {
    g_rp.wanted = false;
    g_rpOffLeft = 4;
  }
  g_rpSentMs = now - 1000;  // at the next pass
  g_h.log->printf("Cluster: pairing %s at %012llx\n", on ? "on" : "off", static_cast<unsigned long long>(id));
  return true;
}

const RemotePairing &remotePairing() { return g_rp; }
uint64_t pairingFrom() { return g_pairFrom; }

static void pairReport(uint64_t to) {
  cluster::PairMsg m = g_h.pairing ? g_h.pairing() : cluster::PairMsg{};
  m.ask = false;
  if (!m.on) m.why = g_pairWhy;
  g_core->sendPair(to, m);
}

static void onPair(const cluster::PairMsg &m) {
  const uint32_t now = g_h.clock->millis();
  if (!m.ask) {  // how it goes at the member we run it on
    if (m.from == g_rp.id) g_rp.said = m, g_rp.saidMs = now ? now : 1;
    return;
  }
  if (!g_h.setPairing || !g_h.pairing) return;
  const bool onNow = g_h.pairing().on;
  if (m.on) {
    // Started here unless it's on already (from this node's own page, say: then it's left to it),
    // or it failed for the same node a moment ago (no room for another light: said in the answer)
    const bool failedLately = g_pairTriedFrom == m.from && g_pairTriedMs && now - g_pairTriedMs < kRemoteRetryMs;
    if (!onNow && !failedLately) {
      const char *why = g_h.setPairing(true);
      g_pairTriedFrom = m.from;
      g_pairTriedMs = now ? now : 1;
      g_pairWhy = why ? why : "";
      g_h.log->printf("Cluster: %012llx turned pairing on here%s%s\n", static_cast<unsigned long long>(m.from),
                      why ? ": couldn't, " : "", why ? why : "");
      if (!why) g_pairFrom = m.from;
    }
    if (g_pairFrom == m.from) g_pairFromMs = now;
  } else {
    if (g_pairFrom == m.from) {
      g_pairFrom = 0;
      if (onNow) g_h.setPairing(false);
    }
    if (g_pairTriedFrom == m.from) g_pairTriedFrom = 0, g_pairTriedMs = 0, g_pairWhy.clear();
  }
  pairReport(m.from);
}

static void pairLoop(uint32_t now) {
  if (g_rp.id && (g_rp.wanted || g_rpOffLeft) && now - g_rpSentMs >= 1000) {
    g_rpSentMs = now;
    if (g_rp.wanted && static_cast<int32_t>(now - g_rpUntilMs) >= 0) g_rp.wanted = false, g_rpOffLeft = 4;
    if (!g_rp.wanted) g_rpOffLeft--;
    sendPairAsk(g_rp.id, g_rp.wanted);
  }
  if (g_pairFrom && g_h.pairing && !g_h.pairing().on) g_pairFrom = 0;  // it ran out, or ran out of room
  if (g_pairFrom && now - g_pairFromMs >= kRemoteQuietMs) {
    g_h.log->printf("Cluster: %012llx is no longer heard: pairing off here\n", static_cast<unsigned long long>(g_pairFrom));
    g_pairFrom = 0;
    if (g_h.setPairing) g_h.setPairing(false);
  }
  if (g_pairTriedMs && now - g_pairTriedMs >= kRemoteQuietMs && !g_pairFrom) g_pairTriedFrom = 0, g_pairTriedMs = 0, g_pairWhy.clear();
}

// ---- firmware over the cluster link (0.39.0, aether/fw_link.h) ----
// The running image, its size and SHA-256 (worked out the first time it's sent: it doesn't change)
static const esp_partition_t *g_fwPart = nullptr;
static uint32_t g_fwSize = 0;
static uint8_t g_fwSha[32];

static bool readOwn(uint32_t off, uint8_t *buf, size_t n) {
  return g_fwPart && off + n <= g_fwSize && esp_partition_read(g_fwPart, off, buf, n) == ESP_OK;
}

static bool ownFirmware(std::string &err) {
  if (g_fwSize) return true;
  const esp_partition_t *part = esp_ota_get_running_partition();
  const uint32_t size = ESP.getSketchSize();  // the image, from its header to its hash
  if (!part || !size || size > part->size || size > fw_link::kMaxImage) return err = "this node couldn't read its own firmware", false;
  std::unique_ptr<uint8_t[]> buf(new (std::nothrow) uint8_t[4096]);
  if (!buf) return err = "no memory free just now: try again in a moment", false;
  mbedtls_sha256_context c;
  mbedtls_sha256_init(&c);
  mbedtls_sha256_starts_ret(&c, 0);
  bool ok = true;
  for (uint32_t off = 0; ok && off < size; off += 4096) {
    const size_t n = std::min<uint32_t>(4096, size - off);
    ok = esp_partition_read(part, off, buf.get(), n) == ESP_OK && mbedtls_sha256_update_ret(&c, buf.get(), n) == 0;
    if (!(off & 0x3FFFF)) esp_task_wdt_reset(), diag::beat();
  }
  ok = ok && mbedtls_sha256_finish_ret(&c, g_fwSha) == 0;
  mbedtls_sha256_free(&c);
  if (!ok) return err = "this node couldn't read its own firmware", false;
  g_fwPart = part;
  g_fwSize = size;
  return true;
}

class ShaHash : public fw_link::Hash {
 public:
  ShaHash() { mbedtls_sha256_init(&c_); }
  void begin() override {
    mbedtls_sha256_free(&c_);
    mbedtls_sha256_init(&c_);
    mbedtls_sha256_starts_ret(&c_, 0);
  }
  void update(const uint8_t *b, size_t n) override { mbedtls_sha256_update_ret(&c_, b, n); }
  void finish(uint8_t out[32]) override { mbedtls_sha256_finish_ret(&c_, out); }

 private:
  mbedtls_sha256_context c_;
};

// Into the other app slot with Update, as an upload is: the board marker is looked for as it comes,
// and the trial (ota_guard) is set before the image is made the boot image. Bluetooth and the
// inputs carry on meanwhile (the loop isn't held, as it is by an upload): the lights keep running
// until the restart.
class UpdateSink : public fw_link::Sink {
 public:
  std::string begin(uint32_t size) override {
    if (g_updating) return "it is installing other firmware already";
    if (ESP.getMaxAllocHeap() < 12 * 1024) return "it hasn't the free memory just now";
    board_ = board_marker::Finder();
    if (!Update.begin(size)) return std::string("it couldn't start the update (") + Update.errorString() + ")";
    open_ = true;
    return "";
  }
  std::string write(const uint8_t *b, size_t n) override {
    board_.feed(b, n);
    if (board_.otherBoard(g_h.board.c_str())) return "that firmware is for the " + board_.board() + " board";
    if (Update.write(const_cast<uint8_t *>(b), n) != n) return std::string("it couldn't write it (") + Update.errorString() + ")";
    return "";
  }
  std::string finish() override {
    open_ = false;
    ota_guard::startTrial();  // (before Update.end() makes it the boot image, as for an upload)
    if (Update.end()) return "";
    const std::string e = Update.errorString();
    ota_guard::clearTrial();
    Update.abort();
    return "the new firmware didn't check out (" + e + ")";
  }
  void abort() override {
    if (open_) Update.abort();
    open_ = false;
  }

 private:
  board_marker::Finder board_;
  bool open_ = false;
};

static ShaHash g_fwHash;
static UpdateSink g_fwSink;
static fw_link::Sender *g_fwTx = nullptr;
static fw_link::Receiver *g_fwRx = nullptr;
static std::string g_fwTxName, g_fwRxName;  // the other node's name (it may be gone from the table when it restarts)
static fw_link::State g_fwTxWas = fw_link::State::Idle, g_fwRxWas = fw_link::State::Idle;
static uint32_t g_fwInstalledMs = 0;  // installed here: restart a moment later

static std::string nameOf(uint64_t id) {
  const cluster::Member *m = std::as_const(*g_core).member(id);
  if (m) return m->name;
  char b[16];
  snprintf(b, sizeof b, "%012llx", static_cast<unsigned long long>(id));
  return b;
}

static void fwLoop(uint32_t now) {
  g_fwTx->tick();
  g_fwRx->tick();
  const fw_link::Progress &t = g_fwTx->progress(), &r = g_fwRx->progress();
  if (t.state != g_fwTxWas) {
    if (t.state == fw_link::State::Moving && g_fwTxWas == fw_link::State::Offering)
      g_h.log->printf("Cluster: %s took the offer of this node's firmware\n", g_fwTxName.c_str());
    else if (t.state == fw_link::State::Done)
      addEvent(0, g_fwTxName + " installed " + t.fw + " from this node over the cluster link and is restarting onto it");
    else if (t.state == fw_link::State::Failed)
      addEvent(1, "Couldn't update " + g_fwTxName + " over the cluster link: " + t.why + ". It keeps its firmware");
    g_fwTxWas = t.state;
  }
  if (r.state != g_fwRxWas) {
    if (r.state == fw_link::State::Moving) {
      g_fwRxName = nameOf(r.peer);
      addEvent(0, "Taking firmware " + r.fw + " from " + g_fwRxName + " over the cluster link (" + std::to_string(r.size / 1024) + " KB)");
    } else if (r.state == fw_link::State::Done) {
      addEvent(0, "Installed firmware " + r.fw + " from " + g_fwRxName + ": restarting onto it");
      g_fwInstalledMs = now ? now : 1;
    } else if (r.state == fw_link::State::Failed && g_fwRxWas == fw_link::State::Moving) {
      addEvent(1, "Couldn't take firmware from " + g_fwRxName + ": " + r.why + ". This node keeps its firmware");
    } else if (r.state == fw_link::State::Failed) {
      g_h.log->printf("Cluster: refused firmware %s from %s: %s\n", r.fw.c_str(), nameOf(r.peer).c_str(), r.why.c_str());
    }
    g_fwRxWas = r.state;
  }
  // Installed: a moment for its answer to go out (said three times), then the cluster is told this
  // node is updating, and it restarts (loop())
  if (g_fwInstalledMs && !g_updating && now - g_fwInstalledMs >= fw_link::kStatusEveryMs * fw_link::kStatusTimes + 100) updating(true);
}

bool sendFirmware(uint64_t id, std::string &err) {
  if (!g_core || !g_core->active()) return err = "this node isn't in a cluster", false;
  if (id == g_selfId || !std::as_const(*g_core).member(id)) return err = "that node isn't heard in the cluster now", false;
  if (g_updating || g_fwRx->busy()) return err = "this node is taking new firmware itself", false;
  if (g_fwTx->busy()) return err = "this node is sending its firmware to " + g_fwTxName + " already", false;
  if (!ownFirmware(err)) return false;
  const std::string why = g_fwTx->start(id, esp_random() | 1, g_fwSize, g_fwSha, g_h.board, g_h.firmware);
  if (!why.empty()) return err = why, false;
  g_fwTxName = nameOf(id);
  g_fwTxWas = fw_link::State::Offering;
  g_h.log->printf("Cluster: offering this node's firmware (%s, %u KB) to %s\n", g_h.firmware.c_str(), (unsigned)(g_fwSize / 1024),
                  g_fwTxName.c_str());
  return true;
}

void cancelFirmware() {
  if (g_fwTx) g_fwTx->cancel();
}

FwTransfer firmwareSending() {
  FwTransfer f;
  if (g_fwTx) f.p = g_fwTx->progress(), f.name = g_fwTxName;
  return f;
}

FwTransfer firmwareTaking() {
  FwTransfer f;
  if (g_fwRx) f.p = g_fwRx->progress(), f.name = g_fwRxName.empty() && f.p.peer ? nameOf(f.p.peer) : g_fwRxName;
  return f;
}

bool takingFirmware() { return g_fwRx && (g_fwRx->busy() || g_fwRx->installed()); }

void begin(const Hooks &h) {
  g_h = h;
  static cluster::Core core(g_radio, g_crypto, *h.clock);
  g_core = &core;
  core.onOutput = onOutput;
  core.onState = onState;
  core.onTiming = onTiming;
  core.onInput = onInput;
  core.onControl = [](uint64_t, const std::string &cmd) { return g_h.control ? g_h.control(cmd) : 501; };
  core.onPair = onPair;
  static fw_link::Sender tx(*h.clock, [](const uint8_t *b, size_t n) { return g_core->sendFw(b, n); }, readOwn);
  static fw_link::Receiver rx(*h.clock, [](const uint8_t *b, size_t n) { return g_core->sendFw(b, n); }, g_fwSink, g_fwHash);
  g_fwTx = &tx, g_fwRx = &rx;
  core.onFw = [](uint64_t from, const uint8_t *b, size_t n) {
    g_fwTx->onFrame(from, b, n);
    g_fwRx->onFrame(from, b, n);
  };
  h.node->inputTap = onInputTap;
  g_rx = xMessageBufferCreate(kRxBytes);
  g_prefsOpen = g_prefs.begin("cluster", false);
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  g_selfId = cluster::macId(mac);
  memcpy(g_selfMac, mac, 6);
  tx.setSelf(g_selfId);
  rx.setSelf(g_selfId, h.board, h.firmware);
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
    v.counter = g_prefs.getUInt("vc", 0);
    v.origin = g_prefs.getULong64("vo", 0);
    if (g_prefs.getUInt("vw", 0) == fwMark()) {
      g_lastHash = g_prefs.getUInt("vh", 0);
    } else {
      // The first start of another firmware version. The same settings and show can come out as
      // different text (a new field, one that moved from each node's own to the cluster's), and
      // that is not a change anybody made: it isn't published as one. It used to be, so as a
      // cluster was updated every node in turn sent its own copy out as the newest, and the last
      // one's settings, admin password included, replaced everyone's.
      g_prefs.putUInt("vh", g_lastHash);
      g_prefs.putUInt("vw", fwMark());
    }
  }
  g_core->setShared(v, blob);
  g_lastCheckMs = h.clock->millis();
  static adopt::NewNode nn(g_adoptRadio, g_adoptCrypto, *h.clock);
  static adopt::Scout sc(g_adoptRadio, g_adoptCrypto, *h.clock);
  g_new = &nn, g_scout = &sc;
  if (!nn.begin(g_selfId, h.cfg->name, h.board, h.firmware)) h.log->write("WARN adopt: couldn't make a key pair\n");
  nn.setChannel = [](uint8_t ch) { esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE); };
  nn.onAdopted = [](const adopt::Creds &c, uint64_t from) {
    const bool ok = g_h.adopted && g_h.adopted(c);
    g_h.log->printf("Adopt: %s by %012llx (%s%s%s)\n", ok ? "adopted" : "refused", static_cast<unsigned long long>(from),
                    c.ssid.empty() ? "no Wi-Fi" : c.ssid.c_str(), c.cluster.empty() ? "" : ", cluster ", c.cluster.c_str());
    return ok;
  };
  reconfigure();
}

void reconfigure() {
  if (!g_core) return;  // not started yet
  const NodeConfig &c = *g_h.cfg;
  g_core->setSelf(g_selfId, c.name, c.clusterPriority, c.sidusAddr);
  g_core->setNet(g_h.ip ? g_h.ip() : 0, c.osc ? c.oscPort : 0);
  const bool on = !c.clusterName.empty();
  if (on) g_crypto.setKey(c.clusterKey);
  if (!cluster_net::parsePeers(c.clusterPeers, g_cfgPeers)) g_cfgPeers.clear();
  // The radio runs in or out of a cluster: a new node is adopted over it
  if (!startRadio()) g_h.log->write("WARN cluster: couldn't start ESP-NOW\n");
  g_core->setActive(on && g_radio.up);
}

void created() {
  const std::string blob = buildBlob();
  g_lastHash = cluster::hash(blob);
  g_core->localChange(blob);
  saveVersion();
}

void checkNow() {
  if (g_h.clock) g_lastCheckMs = g_h.clock->millis() - kCheckMs;
}

void joined() {
  const std::string blob = buildBlob();
  g_lastHash = cluster::hash(blob);
  g_core->setShared(cluster::Version(), blob);  // the oldest there is: any member's is newer
  saveVersion();
}

// A new node says so and looks for the others' channel; a node on a network (or in a cluster)
// says Here and lists the new ones. Off while this node has its own job on the radio.
static void adoptLoop(uint32_t now) {
  if (!g_new || !g_scout || !g_radio.up) return;
  const NodeConfig &c = *g_h.cfg;
  const bool net = g_h.onNetwork && g_h.onNetwork();
  bool hasShow = !g_h.show->scenes.empty() || !g_h.show->schedule.empty();
  for (const CueList &l : g_h.show->lists) hasShow = hasShow || !l.cues.empty();
  const bool fresh = adoptable(c, hasShow, net);
  g_new->setOn(fresh);  // (it stays on once adopted, to answer again: A-124)
  // Not while a phone or laptop is on the access point, nor for a minute after one was (it may be
  // joining again: A-67). Hopping otherwise mostly stays on the access point's own channel.
  static uint32_t clientAt = 0;
  if (g_h.apClients && g_h.apClients() > 0) clientAt = now ? now : 1;
  g_new->setHopAllowed(!clientAt || now - clientAt >= 60000);
  static bool homeSet = false;
  if (fresh && !homeSet) homeSet = true, g_new->setHome(wifiChannel());
  g_scout->setOn(!fresh && (net || !c.clusterName.empty()));
  static uint32_t lastSelf = 0;
  if (now - lastSelf >= 1000 || !lastSelf) {
    lastSelf = now ? now : 1;
    g_scout->setSelf(g_selfId, c.name, c.clusterName, wifiChannel());
  }
  g_new->tick();
  g_scout->tick();
}

void loop() {
  if (!g_core) return;
  if (g_updating) {
    // Firmware taken over the link is in: restart onto it (the others were told it's updating)
    if (g_fwInstalledMs && g_h.clock->millis() - g_updatingSinceMs >= 500 && g_h.restart) g_h.restart();
    // Receiving new firmware: the cluster's frames were ignored meanwhile, so the others look gone.
    // Don't act on that (taking the lead, sending lights) in the moment before the restart.
    if (g_h.clock->millis() - g_updatingSinceMs < 180000) return;
    g_updating = false;  // never finished nor failed (it can't happen; just in case): carry on
    startSettling(g_h.clock->millis());
  }
  RxFrame f;
  uint8_t m[6 + cluster::kMaxFrame];
  for (int i = 0; i < 16; i++) {
    const size_t got = xMessageBufferReceive(g_rx, m, sizeof m, 0);
    if (got < 6 + 4) break;
    memcpy(f.mac, m, 6);
    f.len = static_cast<uint8_t>(got - 6);
    memcpy(f.data, m + 6, f.len);
    if (f.data[1] == adopt::kMagic1) {
      if (g_new) g_new->onFrame(f.data, f.len, f.rssi);
      if (g_scout) g_scout->onFrame(f.data, f.len, f.rssi);
    } else if (g_core->active() && f.len >= cluster::kHeader + cluster::kTag) {
      takeFrame(f.mac, f.data, f.len, f.rssi);
    }
  }
  // The same frames over the network (0.36.0): members on other access points and channels
  if (g_sock < 0 && g_h.onNetwork && g_h.onNetwork()) netStart();
  netPoll();
  const uint32_t now = g_h.clock->millis();
  adoptLoop(now);
  if (g_core->active()) pairLoop(now);
  fwLoop(now);  // (also when the link is down: a transfer then times out and is put away)
  showLoop(now);
  if (!g_core->active()) return;
  // The cluster link runs on whatever channel the members' Wi-Fi is on.
  static cluster::ChannelFinder finder;
  static uint32_t lastChan = 0;
  const bool onWifi = WiFi.status() == WL_CONNECTED;
  const bool apUp = (WiFi.getMode() & WIFI_MODE_AP) != 0;
  const bool heard = !g_core->members().empty();
  auto keepChannel = [&](uint8_t ch, const char *why) {
    if (ch < 1 || ch > 13 || ch == g_h.cfg->clusterChannel) return;
    g_h.log->printf("Cluster: channel %u now (was %u): %s\n", ch, g_h.cfg->clusterChannel, why);
    g_h.cfg->clusterChannel = ch;
    if (g_h.saveSettings) g_h.saveSettings();
  };
  // On Wi-Fi: the router decides, and the stored channel follows it (it used to stay what it was
  // when the cluster was made, so a node with no Wi-Fi of its own sat on a channel nobody was on)
  if (onWifi && now - lastChan >= 5000) keepChannel(wifiChannel(), "the Wi-Fi network is on it");
  // No Wi-Fi network and no access point (a wired node): on the stored channel, and if nobody is
  // heard there, look for them
  if (finder.searching() && heard) {
    keepChannel(finder.channel(), "the cluster was found on it");
    addEvent(1, "This node found the cluster on Wi-Fi channel " + std::to_string(finder.channel()) + " and moved its link there");
    finder.found();
    startSettling(now);  // members are here: listen for their leader before running anything
  }
  if (const uint8_t go = finder.step(now, !onWifi && !apUp, heard, g_h.cfg->clusterChannel)) {
    esp_wifi_set_channel(go, WIFI_SECOND_CHAN_NONE);
    // Looking for the others is not the cluster moving: the node goes on running its lights
    // while it looks. (Every hop used to count as a channel change and start the listening
    // period again, so a wired node on its own stopped driving its lights and refused control
    // for about 26 s in every 77.)
    g_settleChannel = go;
  }
  if (now - lastChan >= 5000) {
    lastChan = now;
    if (WiFi.getMode() == WIFI_AP) WiFi.mode(WIFI_AP_STA);
    if (!onWifi && !apUp && !finder.searching() && wifiChannel() != g_h.cfg->clusterChannel)
      esp_wifi_set_channel(g_h.cfg->clusterChannel, WIFI_SECOND_CHAN_NONE);
  }
  cluster::Version v;
  std::string blob;
  if (g_core->takeReceived(v, blob)) {
    applyReceived(v, blob);
  } else if (now - g_lastCheckMs >= kCheckMs) {
    g_lastCheckMs = now;
    g_core->setRoom(cluster::roomFor(ESP.getFreeHeap(), ESP.getMaxAllocHeap()));
    size_t big = 0;
    if (g_core->takeTooBig(v, big)) {
      const bool overLimit = big > cluster::kMaxBlob;  // (bigger than any member takes, T-12)
      const char *why = overLimit ? "bigger than a cluster can share (64 KB)" : "too big for this node's free memory";
      g_h.log->printf("WARN cluster: version %lu (%u KB) is %s\n", (unsigned long)v.counter, (unsigned)(big / 1024 + 1), why);
      addEvent(2, "The cluster's newest settings and show (" + std::to_string(big / 1024 + 1) + " KB) are " + why + ". This node keeps its own and is out of step with the others.");
    }
    // While a newer version is held by a member or on its way, nothing of ours is published: it
    // would go out above the newer one and replace it everywhere (a spare node switched on with an
    // old show did that). What differs here is replaced when the newer version arrives.
    if (g_rebuild) {
      std::string mine = buildBlob();
      if (!mine.empty()) {
        g_rebuild = false;
        g_lastHash = cluster::hash(mine);
        g_core->setShared(g_core->version(), std::move(mine));
        g_versionDue = true;
      }
    } else if (!g_core->behind() && g_settle.done()) {
      // (g_settled: not in the first seconds after a start. "Behind" only knows the members heard
      // so far, and a node that had heard none yet published over a newer version it hadn't seen.)
      const uint32_t changes = g_h.changes ? g_h.changes() : 0;
      const std::string mine = g_recheck.due(changes, now, g_more || !g_h.changes) ? buildBlob() : std::string();
      if (!mine.empty()) {  // "": not due, or no memory to write it out in full just now
        g_recheck.built(changes, now);
        const uint32_t h = cluster::hash(mine);
        if (h != g_lastHash || g_more) {
          g_more = false;
          g_lastHash = h;
          g_core->localChange(mine);
          g_versionDue = true;
        }
      }
    }
  }
  if (g_versionDue && (!g_h.dataSaved || g_h.dataSaved())) {
    g_versionDue = false;
    saveVersion();
  }
  if (g_core->sidusClash()) moveSidusAddress();
  healthLoop(now);
  static uint32_t lastNet = 0;
  if (now - lastNet >= 2000) {  // our address may change
    lastNet = now;
    if (g_h.health) {
      cluster::Health h = g_h.health(true);
      h.updating = g_updating;
      g_core->setHealth(h);
    }
    g_core->setNet(g_h.ip ? g_h.ip() : 0, g_h.cfg->osc ? g_h.cfg->oscPort : 0);
  }
  g_core->tick();
  if (g_core->counter() + 64 >= g_counterMark) saveCounter();
}

bool isUpdating() { return g_updating; }

void updating(bool on) {
  g_updating = on;
  if (on) g_updatingSinceMs = g_h.clock->millis();
  if (!on && g_rx) xMessageBufferReset(g_rx);  // failed: drop what came in before, the others repeat themselves
  if (!on) startSettling(g_h.clock ? g_h.clock->millis() : 0);  // and listen before acting (A-64)
  if (!g_core || !g_h.health) return;
  cluster::Health h = g_h.health(true);
  h.updating = on;
  g_core->setHealth(h);
  if (!on) return;
  // Said three times: broadcasts can be lost, and nothing else goes out until it restarts
  for (int i = 0; i < 3; i++) {
    g_core->helloNow();
    delay(4);
  }
  g_h.log->printf("Cluster: told the others this node is updating\n");
}

const std::vector<Event> &events() { return g_events; }
uint32_t eventCount() { return g_eventCount; }
uint32_t framesDropped() { return g_rxDropped; }

const adopt::NewNode &newNode() { return *g_new; }
const adopt::Scout &scout() { return *g_scout; }

bool adoptNode(uint64_t id, std::string &err) {
  if (!g_scout || !g_scout->on()) return err = "this node isn't on a network or in a cluster", false;
  const NodeConfig &c = *g_h.cfg;
  adopt::Creds cr;
  if (WiFi.status() == WL_CONNECTED) cr.ssid = c.wifiSsid, cr.pass = c.wifiPass;
  if (!c.clusterName.empty()) {
    cr.cluster = c.clusterName;
    memcpy(cr.key, c.clusterKey, 16);
  }
  if (cr.ssid.empty() && cr.cluster.empty()) return err = "this node has no Wi-Fi network or cluster to share", false;
  cr.channel = wifiChannel();
  if (g_scout->clashed(id)) {
    memset(cr.key, 0, 16);
    return err = "two devices are answering as that node, or showing its name or check code: nothing was sent. "
                 "Wait until only one is heard (15 s), or find the other",
           false;
  }
  const bool ok = g_scout->adopt(id, cr);
  memset(cr.key, 0, 16);
  if (!ok) return err = "that node isn't heard any more", false;
  g_h.log->printf("Adopt: sending %s%s%s to %012llx\n", cr.ssid.empty() ? "no Wi-Fi" : cr.ssid.c_str(),
                  cr.cluster.empty() ? "" : ", cluster ", cr.cluster.c_str(), static_cast<unsigned long long>(id));
  return true;
}

const cluster::Core &core() { return *g_core; }

uint8_t wifiChannel() {
  uint8_t ch = 1;
  wifi_second_chan_t second;
  if (esp_wifi_get_channel(&ch, &second) != ESP_OK) ch = 1;
  return ch;
}

uint64_t selfId() { return g_selfId; }
uint32_t netIn() { return g_netIn; }
uint32_t netOut() { return g_netOut; }

bool forwardControl() { return g_core && g_core->active() && !g_core->isLeader(); }

uint16_t sendControl(const std::string &cmd) { return forwardControl() ? g_core->sendControl(cmd) : 0; }

bool yielding() { return g_core && g_core->active() && g_core->yielding(); }

const char *role() {
  if (!g_core || !g_h.clock) return "";
  switch (roleNow(g_h.clock->millis())) {
    case Role::Leader: return "leader";
    case Role::Member: return "member";
    case Role::Settling: return "starting";
    default: return "";
  }
}

uint64_t ownerOf(uint8_t lightId) {
  if (!g_core || !g_core->active()) return 0;
  for (const FixtureConfig &f : g_h.cfg->fixtures)
    if (f.lightId == lightId) return owner(f);
  return 0;
}

bool liveValue(uint8_t lightId, FixtureValues &out) {
  if (!forwardControl() || !g_hasLive[lightId]) return false;
  out = g_live[lightId];
  return true;
}

bool liveLook(uint8_t lightId, FixtureValues &out) {
  if (!forwardControl() || !g_carry.hasSnap[lightId]) return false;
  out = g_carry.snap[lightId];
  return true;
}

bool liveState(cluster::ShowState &out) {
  if (!forwardControl() || !g_carry.stateAt) return false;
  out = g_carry.state;
  return true;
}

uint32_t leaderIp() {
  if (!forwardControl()) return 0;
  const cluster::Member *m = std::as_const(*g_core).member(g_core->leader());
  return m ? m->ip : 0;
}

}  // namespace cluster_link
}  // namespace aether
