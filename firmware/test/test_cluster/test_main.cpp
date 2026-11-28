// Clusters: members find each other, agree on a leader, and a change on any one reaches the rest,
// even over a lossy link; frames from another cluster or replayed ones are thrown away.
#include <ArduinoJson.h>
#include <unity.h>

#include <cstring>
#include <string>
#include <vector>

#include "aether/cluster.h"
#include "aether/config.h"

using namespace aether;
using namespace aether::cluster;

void setUp() {}
void tearDown() {}

struct FakeClock : Clock {
  uint32_t t = 1000;
  uint32_t millis() const override { return t; }
  uint32_t micros() const override { return t * 1000; }
};

// Stand-in for AES-CCM: XOR with the key and the nonce, plus a tag over both. Enough to tell
// keys apart and to catch a changed nonce or body.
struct FakeCrypto : Crypto {
  uint8_t key;
  explicit FakeCrypto(uint8_t k) : key(k) {}
  uint8_t tagOf(const uint8_t nonce[13], const uint8_t *plain, size_t n, int i) const {
    uint32_t h = key * 131u + i;
    for (int k = 0; k < 13; k++) h = h * 31 + nonce[k];
    for (size_t k = 0; k < n; k++) h = h * 31 + plain[k];
    return static_cast<uint8_t>(h >> 3);
  }
  bool seal(const uint8_t nonce[13], const uint8_t *in, size_t n, uint8_t *out) override {
    for (size_t i = 0; i < n; i++) out[i] = in[i] ^ key ^ nonce[i % 13];
    for (int i = 0; i < 8; i++) out[n + i] = tagOf(nonce, in, n, i);
    return true;
  }
  bool open(const uint8_t nonce[13], const uint8_t *in, size_t n, uint8_t *out) override {
    if (n < 8) return false;
    const size_t m = n - 8;
    for (size_t i = 0; i < m; i++) out[i] = in[i] ^ key ^ nonce[i % 13];
    for (int i = 0; i < 8; i++)
      if (in[m + i] != tagOf(nonce, out, m, i)) return false;
    return true;
  }
};

struct Air;
struct Node;

struct FakeRadio : Radio {
  Air *air = nullptr;
  Node *self = nullptr;
  bool send(const uint8_t *frame, size_t n) override;
};

struct Node {
  uint8_t mac[6];
  FakeRadio radio;
  FakeCrypto crypto;
  Core core;
  std::vector<std::vector<uint8_t>> sent;  // every frame this node sent
  Node(uint8_t last, uint8_t key, FakeClock &clock) : crypto(key), core(radio, crypto, clock) {
    const uint8_t m[6] = {0x24, 0x6f, 0x28, 0x00, 0x00, last};
    memcpy(mac, m, 6);
    radio.self = this;
  }
  uint64_t id() const { return macId(mac); }
};

struct Air {
  std::vector<Node *> nodes;
  int dropEvery = 0;  // lose every Nth frame (per receiver)
  int count = 0;
  void deliver(Node *from, const uint8_t *f, size_t n) {
    for (Node *to : nodes) {
      if (to == from) continue;
      if (dropEvery && ++count % dropEvery == 0) continue;
      to->core.onFrame(from->mac, f, n, -50);
    }
  }
};

bool FakeRadio::send(const uint8_t *frame, size_t n) {
  TEST_ASSERT_TRUE(n <= kMaxFrame);
  self->sent.emplace_back(frame, frame + n);
  if (air) air->deliver(self, frame, n);
  return true;
}

static void join(Air &air, Node &n, const char *name, uint8_t priority) {
  n.radio.air = &air;
  air.nodes.push_back(&n);
  n.core.setSelf(n.id(), name, priority, static_cast<uint16_t>(n.mac[5]));
  n.core.setActive(true);
}

// Runs every node for `ms` in 2 ms steps
static void run(FakeClock &clock, Air &air, uint32_t ms) {
  for (uint32_t t = 0; t < ms; t += 2) {
    clock.t += 2;
    for (Node *n : air.nodes) n->core.tick();
  }
}

static std::string bigBlob(size_t n, char seed) {
  std::string s;
  for (size_t i = 0; i < n; i++) s += static_cast<char>('a' + (i * 7 + seed) % 26);
  return s;
}

// Delivers whatever arrived: the app applies it and holds it as its own
static bool applyIfReceived(Node &n, std::string *out = nullptr) {
  Version v;
  std::string blob;
  if (!n.core.takeReceived(v, blob)) return false;
  n.core.setShared(v, blob);
  if (out) *out = blob;
  return true;
}

static void test_members_and_leader() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock), c(0x30, 7, clock);
  join(air, a, "booth", 100);
  join(air, b, "stage", 50);
  join(air, c, "foh", 50);
  run(clock, air, 1500);
  TEST_ASSERT_EQUAL(2, a.core.members().size());
  // lowest priority leads, the lower ID breaks the tie
  TEST_ASSERT_TRUE(b.id() == a.core.leader());
  TEST_ASSERT_TRUE(b.core.isLeader());
  TEST_ASSERT_FALSE(c.core.isLeader());
  // b goes quiet: after 6 s it's gone and c leads
  air.nodes.erase(air.nodes.begin() + 1);
  run(clock, air, 7000);
  TEST_ASSERT_EQUAL(1, a.core.members().size());
  TEST_ASSERT_TRUE(c.core.isLeader());
  TEST_ASSERT_EQUAL_STRING("foh", a.core.members()[0].name.c_str());
}

static void test_change_reaches_everyone() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock), c(0x30, 7, clock);
  join(air, a, "a", 100);
  join(air, b, "b", 100);
  join(air, c, "c", 100);
  run(clock, air, 1200);
  const std::string blob = bigBlob(3000, 1);  // 15 chunks
  a.core.localChange(blob);
  TEST_ASSERT_EQUAL(1, a.core.version().counter);
  run(clock, air, 600);
  std::string got;
  TEST_ASSERT_TRUE(applyIfReceived(b, &got));
  TEST_ASSERT_TRUE(got == blob);
  TEST_ASSERT_TRUE(applyIfReceived(c));
  TEST_ASSERT_FALSE(applyIfReceived(c));  // once
  run(clock, air, 1500);
  TEST_ASSERT_TRUE(a.core.synced());
  TEST_ASSERT_TRUE(b.core.version() == a.core.version());
  // the next change, from another member, goes above it
  b.core.localChange(bigBlob(100, 2));
  TEST_ASSERT_EQUAL(2, b.core.version().counter);
  run(clock, air, 1000);
  TEST_ASSERT_TRUE(applyIfReceived(a));
  TEST_ASSERT_TRUE(applyIfReceived(c));
  TEST_ASSERT_TRUE(b.id() == c.core.version().origin);
  // and an empty blob is a version too
  c.core.localChange("");
  run(clock, air, 1000);
  std::string e = "x";
  TEST_ASSERT_TRUE(applyIfReceived(a, &e));
  TEST_ASSERT_TRUE(e.empty());
}

static void test_late_joiner_asks() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock);
  join(air, a, "a", 100);
  a.core.localChange(bigBlob(1000, 3));
  run(clock, air, 3000);  // sent to nobody
  join(air, b, "b", 100);
  run(clock, air, 3000);  // b hears a's hello, asks, a sends it again
  std::string got;
  TEST_ASSERT_TRUE(applyIfReceived(b, &got));
  TEST_ASSERT_TRUE(got == bigBlob(1000, 3));
}

static void test_lossy_link() {
  FakeClock clock;
  Air air;
  air.dropEvery = 4;
  Node a(0x10, 7, clock), b(0x20, 7, clock);
  join(air, a, "a", 100);
  join(air, b, "b", 100);
  run(clock, air, 2000);
  a.core.localChange(bigBlob(6000, 4));
  bool done = false;
  for (int i = 0; i < 30 && !done; i++) {
    run(clock, air, 500);
    done = applyIfReceived(b);
  }
  TEST_ASSERT_TRUE(done);
  TEST_ASSERT_TRUE(b.core.version() == a.core.version());
}

static void test_other_cluster_and_replays() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock), x(0x30, 9, clock);  // x has another key
  join(air, a, "a", 100);
  join(air, b, "b", 100);
  join(air, x, "x", 1);
  run(clock, air, 1500);
  TEST_ASSERT_EQUAL(1, a.core.members().size());
  TEST_ASSERT_TRUE(a.core.rejected() > 0);
  TEST_ASSERT_FALSE(x.core.isLeader() && a.core.leader() == x.id());
  // b's old hello played back to a is refused
  const uint32_t before = a.core.rejected();
  const std::vector<uint8_t> old = b.sent.front();
  a.core.onFrame(b.mac, old.data(), old.size(), -40);
  TEST_ASSERT_EQUAL(before + 1, a.core.rejected());
  // a frame passed off as another type doesn't open
  std::vector<uint8_t> f = b.sent.back();
  f[3] = static_cast<uint8_t>(Type::Request);
  f[4] = 0x7F;  // and a fresh counter, so it isn't just a replay
  a.core.onFrame(b.mac, f.data(), f.size(), -40);
  TEST_ASSERT_EQUAL(before + 2, a.core.rejected());
  // nothing gets through while off
  a.core.setActive(false);
  run(clock, air, 1500);
  TEST_ASSERT_EQUAL(0, a.core.members().size());
}

static void test_sidus_clash() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock);
  join(air, a, "a", 100);
  join(air, b, "b", 100);
  b.core.setSelf(b.id(), "b", 100, 0x10);  // a's address
  run(clock, air, 1500);
  TEST_ASSERT_FALSE(a.core.sidusClash());  // a has the lower ID: it keeps it
  TEST_ASSERT_TRUE(b.core.sidusClash());
  b.core.setSelf(b.id(), "b", 100, 0x02);
  run(clock, air, 1500);
  TEST_ASSERT_FALSE(b.core.sidusClash());
}

static void test_frames_fit() {
  TEST_ASSERT_EQUAL(234, kMaxBody);
  TEST_ASSERT_EQUAL(214, kChunkData);
  FakeClock clock;
  Node a(0x10, 7, clock);
  a.core.setSelf(a.id(), std::string(60, 'n'), 100, 1);  // a long name is cut to 32
  a.core.setActive(true);
  a.core.localChange(bigBlob(500, 5));
  for (int i = 0; i < 100; i++) {
    clock.t += 5;
    a.core.tick();
  }
  TEST_ASSERT_TRUE(a.sent.size() > 3);
  for (const auto &f : a.sent) TEST_ASSERT_TRUE(f.size() <= kMaxFrame);
}

static void test_shared_config() {
  NodeConfig c;
  c.name = "booth";
  c.wifiSsid = "venue";
  c.wifiPass = "secret-wifi";
  c.adminPass = "admin-pw";
  c.apiToken = "tok";
  c.sidusAddr = 3;
  c.universe = 7;
  c.sendMs = 70;
  c.clusterName = "main";
  c.clusterKey[0] = 1;
  addLight(c, 5);
  const std::string j = sharedConfigJson(c);
  JsonDocument doc;
  TEST_ASSERT_TRUE(deserializeJson(doc, j) == DeserializationError::Ok);
  for (const char *const *k = kPerNodeFields; *k; k++) TEST_ASSERT_TRUE_MESSAGE(doc[*k].isNull(), *k);
  TEST_ASSERT_TRUE(j.find("secret-wifi") == std::string::npos);
  TEST_ASSERT_TRUE(j.find("\"sendMs\":70") != std::string::npos);

  NodeConfig d;
  d.name = "stage";
  d.wifiSsid = "other";
  d.sidusAddr = 9;
  d.clusterName = "main";
  d.clusterKey[0] = 1;
  addLight(d, 9);
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(applySharedConfigJson(j, d, err), err.c_str());
  TEST_ASSERT_EQUAL_STRING("stage", d.name.c_str());  // its own fields stay
  TEST_ASSERT_EQUAL_STRING("other", d.wifiSsid.c_str());
  TEST_ASSERT_EQUAL(9, d.sidusAddr);
  TEST_ASSERT_EQUAL(70, d.sendMs);  // the shared ones are taken
  TEST_ASSERT_EQUAL(1, d.universe);  // inputs stay its own
  TEST_ASSERT_EQUAL(1, d.fixtures.size());
  TEST_ASSERT_EQUAL(5, d.fixtures[0].lightId);
  // a per-node field slipped into the JSON is ignored
  TEST_ASSERT_TRUE(applySharedConfigJson("{\"name\":\"evil\",\"wifiPass\":\"x\",\"universe\":8,\"tz\":\"EST5\",\"sendMs\":80}", d, err));
  TEST_ASSERT_EQUAL_STRING("stage", d.name.c_str());
  TEST_ASSERT_EQUAL(1, d.universe);
  TEST_ASSERT_EQUAL_STRING("UTC0", d.tz.c_str());
  TEST_ASSERT_EQUAL(80, d.sendMs);
  // the same settings give the same text (so the change check doesn't fire for nothing)
  TEST_ASSERT_EQUAL_STRING(sharedConfigJson(d).c_str(), sharedConfigJson(d).c_str());
  // the cluster key is a secret
  TEST_ASSERT_TRUE(configToJson(c, false).find("clusterKey") == std::string::npos);
  TEST_ASSERT_TRUE(configToJson(c, true).find("clusterKey") != std::string::npos);
  // a name with no key isn't a cluster; leaving clears the key
  NodeConfig e;
  TEST_ASSERT_FALSE(applyConfigJson("{\"clusterName\":\"x\"}", e, err));
  TEST_ASSERT_TRUE(applyConfigJson("{\"clusterName\":\"x\",\"clusterKey\":\"0102030405060708090a0b0c0d0e0f10\"}", e, err));
  TEST_ASSERT_EQUAL(0x10, e.clusterKey[15]);
  resetNetwork(e);
  TEST_ASSERT_TRUE(e.clusterName.empty());
  TEST_ASSERT_EQUAL(0, e.clusterKey[0]);
}

static void test_shared_sidus_address_moves() {
  // The cluster's lights use our Sidus address: ours moves out of the way
  NodeConfig src;
  src.hasSidusKeys = true;
  src.sidusNetKey[0] = 1;
  uint8_t dk[16] = {1};
  addAputureLight(src, 0x0004, 2, dk, "");
  src.sidusAddr = 1;
  NodeConfig d;
  d.sidusAddr = 5;
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(applySharedConfigJson(sharedConfigJson(src), d, err), err.c_str());
  TEST_ASSERT_TRUE(d.sidusAddr < 4 || d.sidusAddr > 5);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_members_and_leader);
  RUN_TEST(test_change_reaches_everyone);
  RUN_TEST(test_late_joiner_asks);
  RUN_TEST(test_lossy_link);
  RUN_TEST(test_other_cluster_and_replays);
  RUN_TEST(test_sidus_clash);
  RUN_TEST(test_frames_fit);
  RUN_TEST(test_shared_config);
  RUN_TEST(test_shared_sidus_address_moves);
  return UNITY_END();
}
