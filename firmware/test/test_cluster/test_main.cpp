// Clusters: members find each other, agree on a leader, and a change on any one reaches the rest,
// even over a lossy link; frames from another cluster or replayed ones are thrown away.
#include <ArduinoJson.h>
#include <unity.h>

#include <algorithm>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "aether/cluster.h"
#include "aether/cluster_net.h"
#include "aether/cluster_show.h"
#include "aether/config.h"
#include "aether/fw_link.h"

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
  // Different on every call, across every node (two nodes with one sequence would share sessions)
  uint32_t random32() override {
    static uint32_t n = 0;
    return 0x9E3779B9u * ++n;
  }
};

// A node that started later: its clock is behind the others'
struct LateClock : Clock {
  const FakeClock &base;
  uint32_t late;
  LateClock(const FakeClock &b, uint32_t l) : base(b), late(l) {}
  uint32_t millis() const override { return base.t - late; }
  uint32_t micros() const override { return millis() * 1000; }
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
  Node(uint8_t last, uint8_t key, const Clock &clock) : crypto(key), core(radio, crypto, clock) {
    const uint8_t m[6] = {0x24, 0x6f, 0x28, 0x00, 0x00, last};
    memcpy(mac, m, 6);
    radio.self = this;
  }
  uint64_t id() const { return macId(mac); }
};

struct Air {
  std::vector<Node *> nodes;
  int dropEvery = 0;  // lose every Nth frame (per receiver)
  // One count per receiver: with a shared one, a reply sent from inside a delivery (the leader's
  // Ack) shifts the count so that every copy of it lands on a lost slot, which a real link doesn't do
  std::map<const Node *, int> count;
  std::set<const Node *> away;  // out of radio range: nothing reaches them, nothing of theirs is heard
  // Drops a frame when it says so (`to`: the receiver it's for)
  std::function<bool(const Node *from, const uint8_t *f, size_t n)> drop;
  const Node *to = nullptr;
  void deliver(Node *from, const uint8_t *f, size_t n) {
    if (away.count(from)) return;
    for (Node *t : nodes) {
      if (t == from || away.count(t)) continue;
      if (dropEvery && ++count[t] % dropEvery == 0) continue;
      to = t;
      if (drop && drop(from, f, n)) continue;
      t->core.onFrame(from->mac, f, n, -50);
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
  n.core.setClaimDelay(1200);  // (4 s on a node) one Hello's time to hear a leader, so the tests stay short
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

// A-46: a node that restarts has no record of the others' frame counters. A recording of a
// member's frames, played back then with that member away, made it a member again and ran its
// Control frames; a recording of the leader's re-sent old levels. Neither passes now.
static void test_recorded_frames_are_refused_after_a_restart() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock);
  join(air, a, "a", 100);
  join(air, b, "b", 100);
  run(clock, air, 3000);
  TEST_ASSERT_TRUE(a.core.isLeader());  // the lowest ID
  TEST_ASSERT_TRUE(a.id() == b.core.leader());
  int controls = 0, outputs = 0;
  a.core.onControl = [&](uint64_t, const std::string &) { return controls++, 200; };
  b.core.onOutput = [&](bool, bool, const LightValue *, size_t) { outputs++; };
  TEST_ASSERT_TRUE(b.core.sendControl("/api/blackout?on=1\n"));
  LightValue v[1];
  v[0].lightId = 1, v[0].v.dim = 255;
  TEST_ASSERT_TRUE(a.core.sendOutput(false, v, 1));
  run(clock, air, 2000);
  TEST_ASSERT_EQUAL(1, controls);
  TEST_ASSERT_EQUAL(1, outputs);
  const std::vector<std::vector<uint8_t>> fromA = a.sent, fromB = b.sent;

  // b is switched off and a restarts: b's frames, played back to a, are all refused
  air.away.insert(&b);
  a.core.setActive(false);
  a.core.setActive(true);
  run(clock, air, 500);
  uint32_t before = a.core.rejected();
  for (const auto &f : fromB) a.core.onFrame(b.mac, f.data(), f.size(), -40);
  TEST_ASSERT_EQUAL(1, controls);
  TEST_ASSERT_EQUAL(0, a.core.members().size());
  TEST_ASSERT_TRUE(a.core.rejected() > before);
  // b comes back: it hears a's new session, echoes it, and is taken again
  air.away.erase(&b);
  run(clock, air, 6000);
  TEST_ASSERT_EQUAL(1, a.core.members().size());
  TEST_ASSERT_TRUE(a.core.isLeader());
  TEST_ASSERT_TRUE(b.core.sendControl("/api/blackout?on=0\n"));
  run(clock, air, 1000);
  TEST_ASSERT_EQUAL(2, controls);

  // the other way: a is away and b restarts. The leader's recorded frames don't make it the
  // leader again at b, nor set b's lights
  air.away.insert(&a);
  b.core.setActive(false);
  b.core.setActive(true);
  run(clock, air, 500);
  before = b.core.rejected();
  for (const auto &f : fromA) b.core.onFrame(a.mac, f.data(), f.size(), -40);
  TEST_ASSERT_EQUAL(1, outputs);
  TEST_ASSERT_EQUAL(0, b.core.members().size());
  TEST_ASSERT_FALSE(a.id() == b.core.leader());
  TEST_ASSERT_TRUE(b.core.rejected() > before);
  air.away.erase(&a);
  run(clock, air, 6000);
  TEST_ASSERT_TRUE(a.id() == b.core.leader());
  TEST_ASSERT_TRUE(a.core.sendOutput(false, v, 1));
  run(clock, air, 500);
  TEST_ASSERT_EQUAL(2, outputs);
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

// A-64: a node coming back onto the link (here: after a failed upload, its members gone quiet in
// its table) listens before it may act: 3 s after it hears someone, or 10 s alone
static void test_settle_before_acting() {
  cluster::Settle s;
  s.start(1000);
  TEST_ASSERT_FALSE(s.settled(2000, false));
  TEST_ASSERT_FALSE(s.settled(4000, true));  // first heard at 4000
  TEST_ASSERT_FALSE(s.settled(6999, true));
  TEST_ASSERT_TRUE(s.settled(7000, true));
  TEST_ASSERT_TRUE(s.done());
  // settled, then an upload that fails: it listens again
  s.start(40000);
  TEST_ASSERT_FALSE(s.done());
  TEST_ASSERT_FALSE(s.settled(40000, false));
  TEST_ASSERT_FALSE(s.settled(49999, false));
  TEST_ASSERT_TRUE(s.settled(50000, false));  // nobody there: on its own after 10 s
  // and across millis() wrapping
  s.start(0xFFFFF000u);
  TEST_ASSERT_FALSE(s.settled(0x00000100u, false));
  TEST_ASSERT_TRUE(s.settled(0xFFFFF000u + 10000u, false));
}

// The cluster's access-point password can be chosen (0.21.0): checked, shared with every member
// as it is ("" = the one from the key, so going back to it is shared too), kept when a sender
// from before 0.21.0 leaves it out, never shown in the public settings, cleared by a network reset
static void test_cluster_ap_password() {
  NodeConfig c;
  c.clusterName = "main";
  c.clusterKey[0] = 1;
  std::string err;
  TEST_ASSERT_FALSE(applyConfigJson("{\"clusterApPass\":\"short\"}", c, err));
  TEST_ASSERT_TRUE(c.clusterApPass.empty());
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson("{\"clusterApPass\":\"church-booth-one\"}", c, err), err.c_str());
  TEST_ASSERT_EQUAL_STRING("church-booth-one", c.clusterApPass.c_str());
  TEST_ASSERT_TRUE(applyConfigJson("{\"clusterApPass\":\"\"}", c, err));  // blank keeps it
  TEST_ASSERT_EQUAL_STRING("church-booth-one", c.clusterApPass.c_str());
  TEST_ASSERT_TRUE(configToJson(c, false).find("church-booth-one") == std::string::npos);
  TEST_ASSERT_TRUE(configToJson(c, false).find("\"clusterApPassSet\":true") != std::string::npos);
  // a change of it needs the login a takeover needs
  NodeConfig before = c;
  before.clusterApPass.clear();
  TEST_ASSERT_TRUE(handsOverNode(before, c));

  NodeConfig member;
  member.clusterName = "main";
  member.clusterKey[0] = 1;
  TEST_ASSERT_TRUE_MESSAGE(applySharedConfigJson(sharedConfigJson(c), member, err), err.c_str());
  TEST_ASSERT_EQUAL_STRING("church-booth-one", member.clusterApPass.c_str());
  // back to the one from the key, on one member: every member goes back
  TEST_ASSERT_TRUE(applyConfigJson("{\"clearClusterApPass\":true}", c, err));
  TEST_ASSERT_TRUE(c.clusterApPass.empty());
  TEST_ASSERT_TRUE_MESSAGE(applySharedConfigJson(sharedConfigJson(c), member, err), err.c_str());
  TEST_ASSERT_TRUE(member.clusterApPass.empty());
  // a sender from before 0.21.0 doesn't send it: ours stays; a bad one is not taken
  member.clusterApPass = "keep-this-one";
  TEST_ASSERT_TRUE(applySharedConfigJson("{\"sendMs\":60}", member, err));
  TEST_ASSERT_EQUAL_STRING("keep-this-one", member.clusterApPass.c_str());
  TEST_ASSERT_FALSE(applySharedConfigJson("{\"clusterApPass\":\"abc\"}", member, err));
  TEST_ASSERT_EQUAL_STRING("keep-this-one", member.clusterApPass.c_str());
  // the request to clear it is this node's own, not passed on
  TEST_ASSERT_TRUE(sharedConfigJson(member).find("clearClusterApPass") == std::string::npos);
  resetNetwork(member);
  TEST_ASSERT_TRUE(member.clusterApPass.empty());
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
  // one login for the cluster (0.19.15): a member with no password of its own used to stay open
  TEST_ASSERT_EQUAL_STRING("admin-pw", d.adminPass.c_str());
  TEST_ASSERT_EQUAL_STRING("tok", d.apiToken.c_str());
  {
    // The password removed on one member is removed on all. Since 0.19.21 that takes someone
    // removing it: a member that simply has none doesn't take the others' away (see
    // test_a_password_is_only_removed_on_purpose).
    NodeConfig none = c, member = d;
    none.adminPass.clear();
    TEST_ASSERT_TRUE_MESSAGE(applySharedConfigJson(sharedConfigJson(none), member, err), err.c_str());
    TEST_ASSERT_EQUAL_STRING("admin-pw", member.adminPass.c_str());
    TEST_ASSERT_TRUE_MESSAGE(applyConfigJson("{\"clearAdminPass\":true}", none, err), err.c_str());
    TEST_ASSERT_TRUE_MESSAGE(applySharedConfigJson(sharedConfigJson(none), member, err), err.c_str());
    TEST_ASSERT_EQUAL_STRING("", member.adminPass.c_str());
    // a sender from before 0.19.15 doesn't send it: ours stays
    member.adminPass = "keep-me";
    TEST_ASSERT_TRUE(applySharedConfigJson("{\"sendMs\":60}", member, err));
    TEST_ASSERT_EQUAL_STRING("keep-me", member.adminPass.c_str());
  }
  TEST_ASSERT_EQUAL(1, d.fixtures.size());
  TEST_ASSERT_EQUAL(5, d.fixtures[0].lightId);
  // a per-node field slipped into the JSON is ignored
  TEST_ASSERT_TRUE(applySharedConfigJson("{\"name\":\"evil\",\"wifiPass\":\"x\",\"universe\":8,\"tz\":\"EST5\",\"sendMs\":80}", d, err));
  TEST_ASSERT_EQUAL_STRING("stage", d.name.c_str());
  TEST_ASSERT_EQUAL(1, d.universe);
  TEST_ASSERT_EQUAL_STRING("EST5", d.tz.c_str());  // the time zone is the cluster's (0.19.16): the leader runs the schedule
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

// The node up longest stays leader when one with the same priority and a lower ID joins
// (a node that restarts doesn't take over again); a lower priority still wins
// The node that leads keeps the lead: one that joins later follows it, lower ID or not. A lower
// priority number takes it over.
static void test_leader_keeps_the_lead() {
  FakeClock clock;
  Air air;
  Node a(0x40, 7, clock), b(0x10, 7, clock);
  join(air, a, "booth", 100);
  run(clock, air, 2000);
  TEST_ASSERT_TRUE(a.core.isLeader());
  join(air, b, "stage", 100);  // the lower ID, and it would have led had they started together
  run(clock, air, 5000);
  TEST_ASSERT_TRUE(a.core.isLeader());
  TEST_ASSERT_FALSE(b.core.isLeader());
  TEST_ASSERT_TRUE(a.id() == b.core.leader());
  b.core.setSelf(b.id(), "stage", 50, 0x10);
  run(clock, air, 1500);
  TEST_ASSERT_TRUE(b.core.isLeader());
  TEST_ASSERT_FALSE(a.core.isLeader());
  TEST_ASSERT_TRUE(b.id() == a.core.leader());
}

static int leaders(const Air &air) {
  int n = 0;
  for (Node *x : air.nodes) n += x->core.isLeader();
  return n;
}

// Nodes switched on within seconds of each other. The old rule compared when each started, as
// each node estimated it: around the 10 s margin two nodes each saw themselves as the elder and
// both led, and the estimate moved with every Hello. Now there is one leader, and it doesn't change.
static void test_one_leader_whatever_the_start_times() {
  for (uint32_t late : {0u, 9000u, 9500u, 9999u, 10000u, 10001u, 10500u, 11000u}) {
    FakeClock clock;
    clock.t = 600000;
    LateClock lc(clock, late);
    Air air;
    Node a(0x40, 7, clock), b(0x10, 7, lc);
    join(air, a, "a", 100);
    join(air, b, "b", 100);
    run(clock, air, 3000);
    TEST_ASSERT_EQUAL(1, leaders(air));
    const uint64_t first = a.core.leader();
    TEST_ASSERT_TRUE(first == b.core.leader());
    for (int step = 0; step < 300; step++) {  // ten more minutes, checked every 2 s
      run(clock, air, 2000);
      TEST_ASSERT_EQUAL(1, leaders(air));
      TEST_ASSERT_TRUE(first == a.core.leader());
      TEST_ASSERT_TRUE(first == b.core.leader());
    }
  }
}

// Uptimes 30, 15 and 0 days apart: past 24.8 days the old comparison turned round and three
// nodes could each name a different leader
static void test_one_leader_at_long_uptimes() {
  FakeClock clock;
  clock.t = 2592000000u + 5000;  // 30 days up
  LateClock mid(clock, 1296000000u), fresh(clock, 2592000000u);  // 15 days, and just started
  Air air;
  Node a(0x30, 7, clock), b(0x20, 7, mid), c(0x10, 7, fresh);
  join(air, a, "a", 100);
  join(air, b, "b", 100);
  join(air, c, "c", 100);
  run(clock, air, 3000);
  TEST_ASSERT_EQUAL(1, leaders(air));
  TEST_ASSERT_TRUE(a.core.leader() == b.core.leader());
  TEST_ASSERT_TRUE(b.core.leader() == c.core.leader());
  run(clock, air, 60000);
  TEST_ASSERT_EQUAL(1, leaders(air));
}

// Two halves of a cluster that couldn't hear each other each have a leader. When they can again,
// one follows the other and it stays that way.
static void test_two_leaders_become_one() {
  FakeClock clock;
  Air left, right;
  Node a(0x10, 7, clock), b(0x20, 7, clock);
  join(left, a, "a", 100);
  join(right, b, "b", 100);
  for (uint32_t t = 0; t < 3000; t += 2) {
    clock.t += 2;
    a.core.tick();
    b.core.tick();
  }
  TEST_ASSERT_TRUE(a.core.isLeader());
  TEST_ASSERT_TRUE(b.core.isLeader());
  Air air;  // they hear each other again
  a.radio.air = &air, b.radio.air = &air;
  air.nodes = {&a, &b};
  run(clock, air, 3000);
  TEST_ASSERT_EQUAL(1, leaders(air));
  TEST_ASSERT_TRUE(a.core.leader() == b.core.leader());
  const uint64_t who = a.core.leader();
  run(clock, air, 30000);
  TEST_ASSERT_EQUAL(1, leaders(air));
  TEST_ASSERT_TRUE(who == a.core.leader());
}

// A cluster updated a node at a time: while one member still runs firmware from before 0.19.16
// everyone uses its rule, so they agree; when it's updated, whoever led carries on.
static void test_old_and_new_firmware_agree_on_the_leader() {
  FakeClock clock;
  clock.t = 600000;
  LateClock lateB(clock, 60000), lateC(clock, 120000);  // b started 1 min after a, c 2 min after
  Air air;
  Node a(0x30, 7, clock), b(0x20, 7, lateB), c(0x10, 7, lateC);
  a.core.setLegacy(true);  // not updated yet
  join(air, a, "a", 100);
  join(air, b, "b", 100);
  join(air, c, "c", 100);
  run(clock, air, 3000);
  TEST_ASSERT_EQUAL(1, leaders(air));
  TEST_ASSERT_TRUE(a.core.isLeader());  // up longest, by the old rule
  TEST_ASSERT_TRUE(a.id() == b.core.leader());
  TEST_ASSERT_TRUE(a.id() == c.core.leader());
  a.core.setLegacy(false);  // a is updated in place (here without the restart)
  run(clock, air, 5000);
  TEST_ASSERT_EQUAL(1, leaders(air));
  TEST_ASSERT_TRUE(a.core.isLeader());  // not c, though c has the lowest ID
  TEST_ASSERT_TRUE(a.id() == c.core.leader());
  // and the usual way: the old leader goes away to be updated, another member takes over, and
  // keeps the lead when it comes back
  air.nodes.erase(air.nodes.begin());
  run(clock, air, 9000);
  TEST_ASSERT_EQUAL(1, leaders(air));
  const uint64_t took = b.core.leader();
  TEST_ASSERT_TRUE(took == c.core.leader());
  a.core.setActive(false);
  a.core.setActive(true);  // restarted
  air.nodes.push_back(&a);
  run(clock, air, 8000);
  TEST_ASSERT_EQUAL(1, leaders(air));
  TEST_ASSERT_TRUE(took == a.core.leader());
  TEST_ASSERT_FALSE(a.core.isLeader());
}

// A wired node has no Wi-Fi of its own to follow: when the cluster's channel moves it goes looking
static void test_channel_finder() {
  ChannelFinder f;
  uint32_t t = 1000;
  // members heard, or on Wi-Fi, or its access point up: it stays where it is
  for (int i = 0; i < 100; i++, t += 1000) TEST_ASSERT_EQUAL(0, f.step(t, true, true, 6));
  for (int i = 0; i < 100; i++, t += 1000) TEST_ASSERT_EQUAL(0, f.step(t, false, false, 6));
  TEST_ASSERT_FALSE(f.searching());
  // nobody heard: nothing for 10 s, then one channel after another, each once, from the next one up
  uint32_t quiet = t;
  int hops = 0;
  bool seen[14] = {false};
  uint8_t last = 0;
  for (; t < quiet + 10000 + 12 * ChannelFinder::kDwellMs + 500; t += 50) {
    const uint8_t go = f.step(t, true, false, 6);
    if (t - quiet < 10000) TEST_ASSERT_EQUAL(0, go);
    if (go) {
      TEST_ASSERT_TRUE(go >= 1 && go <= 13);
      TEST_ASSERT_FALSE(seen[go]);
      seen[go] = true;
      if (!hops) TEST_ASSERT_EQUAL(7, go);
      hops++, last = go;
      TEST_ASSERT_TRUE(f.searching());
      TEST_ASSERT_EQUAL(go, f.channel());
    }
  }
  TEST_ASSERT_EQUAL(13, hops);
  TEST_ASSERT_EQUAL(6, last);  // round to where it started
  // a full round and nobody: home, and not again for a minute
  uint8_t home = 0;
  for (uint32_t end = t + 3000; t < end; t += 50)
    if (const uint8_t go = f.step(t, true, false, 6)) home = go;
  TEST_ASSERT_EQUAL(6, home);
  TEST_ASSERT_FALSE(f.searching());
  const uint32_t rest = t;
  for (; t < rest + 55000; t += 500) TEST_ASSERT_EQUAL(0, f.step(t, true, false, 6));
  // then it looks again, and this time a member answers on channel 11
  uint8_t at = 0;
  for (uint32_t end = t + 30000; t < end && at != 11; t += 50)
    if (const uint8_t go = f.step(t, true, false, 6)) at = go;
  TEST_ASSERT_EQUAL(11, at);
  TEST_ASSERT_TRUE(f.searching());
  TEST_ASSERT_EQUAL(11, f.channel());  // what the node stores as the cluster's channel
  f.found();
  TEST_ASSERT_EQUAL(0, f.step(t, true, true, 11));
  TEST_ASSERT_FALSE(f.searching());
}

// Output and State reach the members (marked as the leader's); Input only reaches the leader
static void test_show_frames() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock), c(0x30, 7, clock);
  join(air, a, "lead", 10);
  join(air, b, "m1", 100);
  join(air, c, "m2", 100);
  run(clock, air, 1500);
  TEST_ASSERT_TRUE(a.core.isLeader());
  int outs = 0, fromLead = 0, snaps = 0;
  LightValue got[kMaxOutputEntries];
  size_t gotN = 0;
  b.core.onOutput = [&](bool fl, bool snap, const LightValue *v, size_t n) {
    outs++, fromLead += fl, snaps += snap;
    memcpy(got, v, n * sizeof(LightValue));
    gotN = n;
  };
  LightValue v[kMaxOutputEntries];
  for (size_t i = 0; i < kMaxOutputEntries; i++) {
    v[i].lightId = static_cast<uint8_t>(i + 1);
    v[i].v.dim = static_cast<uint8_t>(200 + i % 50), v[i].v.r = 1, v[i].v.g = 2, v[i].v.b = 3, v[i].v.w = static_cast<uint8_t>(i);
  }
  TEST_ASSERT_TRUE(a.core.sendOutput(false, v, kMaxOutputEntries));  // a full frame fits
  TEST_ASSERT_FALSE(a.core.sendOutput(false, v, kMaxOutputEntries + 1));
  TEST_ASSERT_EQUAL(1, outs);
  TEST_ASSERT_EQUAL(1, fromLead);
  TEST_ASSERT_EQUAL(kMaxOutputEntries, gotN);
  TEST_ASSERT_EQUAL(kMaxOutputEntries, got[kMaxOutputEntries - 1].lightId);
  TEST_ASSERT_EQUAL(kMaxOutputEntries - 1, got[kMaxOutputEntries - 1].v.w);
  // a member's frame is delivered too (a snapshot is kept from anyone), but not as the leader's
  TEST_ASSERT_TRUE(c.core.sendOutput(true, v, 3));
  TEST_ASSERT_EQUAL(2, outs);
  TEST_ASSERT_EQUAL(1, fromLead);
  TEST_ASSERT_EQUAL(1, snaps);

  ShowState s, sb;
  bool stLead = false;
  b.core.onState = [&](bool fl, const ShowState &x) { sb = x, stLead = fl; };
  s.cues[0] = 4, s.cues[7] = -1, s.master = 128, s.blackout = true, s.programmer = 3, s.editing = 300;
  TEST_ASSERT_TRUE(a.core.sendState(s));
  TEST_ASSERT_TRUE(stLead);
  TEST_ASSERT_EQUAL(4, sb.cues[0]);
  TEST_ASSERT_EQUAL(-1, sb.cues[7]);
  TEST_ASSERT_EQUAL(128, sb.master);
  TEST_ASSERT_TRUE(sb.blackout);
  TEST_ASSERT_EQUAL(3, sb.programmer);
  TEST_ASSERT_EQUAL(300, sb.editing);
  TEST_ASSERT_TRUE(sb.more);  // the submasters, effects and parks came too (none)
  TEST_ASSERT_EQUAL(0, static_cast<int>(sb.masters.size() + sb.effects.size() + sb.parked.size()));

  // A member's page shows the leader's submasters, effects and parked lights (0.19.19)
  s.masters = {{1, 77}, {4, 255}};
  ShowState::Fx fx;
  fx.id = 9, fx.type = 2, fx.periodMs = 60000, fx.size = 200, fx.spread = 31, fx.lights = {3, 1, 2};
  s.effects = {fx};
  s.parked = {2, 250};
  TEST_ASSERT_TRUE(a.core.sendState(s));
  TEST_ASSERT_EQUAL(4, sb.cues[0]);
  TEST_ASSERT_TRUE(sb.more);
  TEST_ASSERT_FALSE(sb.cut);
  TEST_ASSERT_EQUAL(2, static_cast<int>(sb.masters.size()));
  TEST_ASSERT_EQUAL(4, sb.masters[1].group);
  TEST_ASSERT_EQUAL(77, sb.masters[0].level);
  TEST_ASSERT_EQUAL(1, static_cast<int>(sb.effects.size()));
  TEST_ASSERT_EQUAL(9, sb.effects[0].id);
  TEST_ASSERT_EQUAL(2, sb.effects[0].type);
  TEST_ASSERT_EQUAL(60000, sb.effects[0].periodMs);
  TEST_ASSERT_EQUAL(200, sb.effects[0].size);
  TEST_ASSERT_EQUAL(31, sb.effects[0].spread);
  TEST_ASSERT_TRUE(sb.effects[0].lightsKnown);
  TEST_ASSERT_EQUAL(3, static_cast<int>(sb.effects[0].lights.size()));
  TEST_ASSERT_EQUAL(3, sb.effects[0].lights[0]);  // in order
  TEST_ASSERT_EQUAL(2, static_cast<int>(sb.parked.size()));
  TEST_ASSERT_EQUAL(250, sb.parked[1]);

  // console input: only the leader takes it, with the slots where they belong
  int atA = 0, atC = 0;
  uint8_t slots[512];
  a.core.onInput = [&](const InputMsg &m) {
    atA++;
    TEST_ASSERT_TRUE(m.from == b.id());
    TEST_ASSERT_EQUAL_STRING("Console", m.name);
    TEST_ASSERT_EQUAL(400, m.total);
    memcpy(slots + m.offset, m.slots, m.n);
  };
  c.core.onInput = [&](const InputMsg &) { atC++; };
  uint8_t dmx[400];
  for (int i = 0; i < 400; i++) dmx[i] = static_cast<uint8_t>(i * 3);
  InputMsg m;
  m.tag = 1, m.kind = 1, m.priority = 120, m.total = 400;
  m.setName("Console");
  const size_t cap = kMaxBody - kInputHead - m.nameLen();
  for (size_t off = 0; off < 400; off += cap) {
    m.offset = static_cast<uint16_t>(off), m.slots = dmx + off, m.n = std::min<size_t>(cap, 400 - off);
    TEST_ASSERT_TRUE(b.core.sendInput(m));
  }
  TEST_ASSERT_EQUAL(2, atA);
  TEST_ASSERT_EQUAL(0, atC);
  TEST_ASSERT_EQUAL_MEMORY(dmx, slots, 400);
  m.n = kMaxBody;  // too big for a frame
  TEST_ASSERT_FALSE(b.core.sendInput(m));
}

// A member's command runs on the leader exactly once, even when frames are lost
// Built-in effects ride after the entries: a full set of lights with one takes two frames, and
// every light's fx and rate arrive (lights without one read 0)
static void test_output_effects() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock);
  join(air, a, "lead", 10);
  join(air, b, "m1", 100);
  run(clock, air, 1500);
  int outs = 0;
  LightValue got[256];
  b.core.onOutput = [&](bool, bool, const LightValue *v, size_t n) {
    outs++;
    for (size_t i = 0; i < n; i++) got[v[i].lightId] = v[i];
  };
  LightValue v[kMaxOutputEntries];
  for (size_t i = 0; i < kMaxOutputEntries; i++) v[i].lightId = static_cast<uint8_t>(i + 1), v[i].v.dim = 255;
  TEST_ASSERT_TRUE(a.core.sendOutput(false, v, kMaxOutputEntries));
  TEST_ASSERT_EQUAL(1, outs);  // none: one frame, as before
  v[4].v.setFx(9, 8);
  v[kMaxOutputEntries - 1].v.setFx(15, 0);
  TEST_ASSERT_TRUE(a.core.sendOutput(false, v, kMaxOutputEntries));
  TEST_ASSERT_EQUAL(3, outs);
  TEST_ASSERT_EQUAL(9, got[5].v.fxEffect());
  TEST_ASSERT_EQUAL(8, got[5].v.fxStep());
  TEST_ASSERT_EQUAL(15, got[kMaxOutputEntries].v.fxEffect());
  TEST_ASSERT_EQUAL(0, got[6].v.fx);
  TEST_ASSERT_EQUAL(255, got[kMaxOutputEntries].v.dim);
  // Fire counts follow the effects: every light's arrives, with the effects and values intact
  for (size_t i = 0; i < kMaxOutputEntries; i++) v[i].fire = 0;
  v[4].fire = 3;
  v[7].fire = 250;
  outs = 0;
  for (LightValue &g : got) g = LightValue();
  TEST_ASSERT_TRUE(a.core.sendOutput(false, v, kMaxOutputEntries));
  TEST_ASSERT_EQUAL(2, outs);  // two bytes more per light: still two frames
  TEST_ASSERT_EQUAL(3, got[5].fire);
  TEST_ASSERT_EQUAL(250, got[8].fire);
  TEST_ASSERT_EQUAL(0, got[6].fire);
  TEST_ASSERT_EQUAL(9, got[5].v.fxEffect());
  TEST_ASSERT_EQUAL(15, got[kMaxOutputEntries].v.fxEffect());
  TEST_ASSERT_EQUAL(255, got[kMaxOutputEntries].v.dim);
  // Fire counts without effects
  for (size_t i = 0; i < kMaxOutputEntries; i++) v[i].v.fx = 0;
  outs = 0;
  for (LightValue &g : got) g = LightValue();
  TEST_ASSERT_TRUE(a.core.sendOutput(false, v, kMaxOutputEntries));
  TEST_ASSERT_EQUAL(2, outs);
  TEST_ASSERT_EQUAL(3, got[5].fire);
  TEST_ASSERT_EQUAL(0, got[5].v.fx);
  TEST_ASSERT_EQUAL(255, got[kMaxOutputEntries].v.dim);
}

static void test_control_once() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock), c(0x30, 7, clock);
  join(air, a, "lead", 10);
  join(air, b, "m1", 100);
  join(air, c, "m2", 100);
  run(clock, air, 1500);
  std::vector<std::string> ran;
  a.core.onControl = [&](uint64_t from, const std::string &cmd) {
    TEST_ASSERT_TRUE(from == b.id());
    ran.push_back(cmd);
    return 200;
  };
  int atC = 0;
  c.core.onControl = [&](uint64_t, const std::string &) { return atC++, 200; };
  TEST_ASSERT_FALSE(a.core.sendControl("/api/cue/go\n"));  // the leader runs its own
  TEST_ASSERT_FALSE(b.core.sendControl(std::string(kMaxControl + 1, 'x')));
  TEST_ASSERT_TRUE(b.core.sendControl("/api/fixture/1?dim=255\n"));
  TEST_ASSERT_EQUAL(1, ran.size());
  TEST_ASSERT_EQUAL_STRING("/api/fixture/1?dim=255\n", ran[0].c_str());
  TEST_ASSERT_EQUAL(0, b.core.controlsWaiting());  // answered
  // a lossy link (a quarter of the frames lost, Acks included, so commands are sent again): each
  // command still runs once. Not half: a try needs both the command and its Ack, so at 50% a
  // command can fail all kControlTries, which a member reports as lost
  air.dropEvery = 4;
  for (int i = 0; i < 10; i++) {
    TEST_ASSERT_TRUE(b.core.sendControl("/api/cue/go\n#" + std::to_string(i)));
    run(clock, air, 30);
  }
  run(clock, air, 3000);
  air.dropEvery = 0;
  TEST_ASSERT_EQUAL(0, b.core.controlsWaiting());
  TEST_ASSERT_EQUAL(0, b.core.controlsLost());
  TEST_ASSERT_EQUAL(11, ran.size());
  // Each exactly once, and in order (0.23.0: only the oldest is on the air until it's answered)
  for (int i = 0; i < 10; i++) TEST_ASSERT_EQUAL_STRING(("/api/cue/go\n#" + std::to_string(i)).c_str(), ran[1 + i].c_str());
  TEST_ASSERT_EQUAL(0, atC);
  // the leader is gone: given up after the tries, not run anywhere
  air.nodes.erase(air.nodes.begin());
  TEST_ASSERT_TRUE(b.core.sendControl("/api/release\n"));
  run(clock, air, 1000);
  TEST_ASSERT_EQUAL(0, b.core.controlsWaiting());
  TEST_ASSERT_EQUAL(1, b.core.controlsLost());
  TEST_ASSERT_EQUAL(11, ran.size());
}

static void test_health_in_hello() {
  FakeClock clock;
  Air air;
  Node a(0x0A, 7, clock), b(0x0B, 7, clock);
  join(air, a, "a", 100);
  join(air, b, "b", 100);
  Health h;
  h.link = Link::Wifi;
  h.wifiRssi = -63;
  h.heapKB = 52;
  h.resetReason = 4;
  h.crashes = 2;
  a.core.setHealth(h);
  run(clock, air, 3000);
  const Member *m = std::as_const(b.core).member(a.id());
  TEST_ASSERT_NOT_NULL(m);
  TEST_ASSERT_TRUE(m->health.known);
  TEST_ASSERT_TRUE(m->health.link == Link::Wifi);
  TEST_ASSERT_EQUAL(-63, m->health.wifiRssi);
  TEST_ASSERT_EQUAL(52, m->health.heapKB);
  TEST_ASSERT_EQUAL(4, m->health.resetReason);
  TEST_ASSERT_EQUAL(2, m->health.crashes);
  TEST_ASSERT_FALSE(m->health.updating);
  TEST_ASSERT_EQUAL_STRING("a", m->name.c_str());
  // Updating: said at once, and the link still reads right
  h.updating = true;
  a.core.setHealth(h);
  a.core.helloNow();
  run(clock, air, 50);
  m = std::as_const(b.core).member(a.id());
  TEST_ASSERT_TRUE(m->health.updating);
  TEST_ASSERT_TRUE(m->health.link == Link::Wifi);
  TEST_ASSERT_EQUAL(0, m->health.batteries.size());
  // Its battery lights' readings come after the health
  LightBattery l1, l2;
  l1.light = 2, l1.pct = 77, l1.cable = false, l1.minutes = 300;
  l2.light = 9, l2.pct = 100, l2.cable = true, l2.minutes = 0;
  h.batteries = {l1, l2};
  a.core.setHealth(h);
  a.core.helloNow();
  run(clock, air, 50);
  m = std::as_const(b.core).member(a.id());
  TEST_ASSERT_EQUAL(2, m->health.batteries.size());
  TEST_ASSERT_EQUAL(2, m->health.batteries[0].light);
  TEST_ASSERT_EQUAL(77, m->health.batteries[0].pct);
  TEST_ASSERT_FALSE(m->health.batteries[0].cable);
  TEST_ASSERT_EQUAL(300, m->health.batteries[0].minutes);
  TEST_ASSERT_EQUAL(9, m->health.batteries[1].light);
  TEST_ASSERT_TRUE(m->health.batteries[1].cable);
  TEST_ASSERT_EQUAL(100, m->health.batteries[1].pct);
  TEST_ASSERT_EQUAL(52, m->health.heapKB);  // and the rest as it was
  // More than a Hello has room for (8): every one, in the Battery frame (0.23.0)
  h.batteries.clear();
  for (uint8_t i = 0; i < 10; i++) {
    LightBattery l;
    l.light = static_cast<uint8_t>(i + 1), l.pct = static_cast<uint8_t>(50 + i), l.minutes = static_cast<uint16_t>(400 + i);
    h.batteries.push_back(l);
  }
  a.core.setHealth(h);
  a.core.helloNow();
  run(clock, air, 50);
  m = std::as_const(b.core).member(a.id());
  TEST_ASSERT_EQUAL(10, m->health.batteries.size());
  TEST_ASSERT_EQUAL(8, m->health.batteries[7].light);
  TEST_ASSERT_EQUAL(57, m->health.batteries[7].pct);
  TEST_ASSERT_EQUAL(407, m->health.batteries[7].minutes);
  TEST_ASSERT_EQUAL(10, m->health.batteries[9].light);
  // b sends none (like an older node): still a member, health unknown
  const Member *mb = std::as_const(a.core).member(b.id());
  TEST_ASSERT_NOT_NULL(mb);
  TEST_ASSERT_FALSE(mb->health.known);
}

// ---- versions a node must not publish, or cannot take (0.19.13) -----------------------------------

// A node that knows of a newer version than its own is "behind" until it has applied it. The app
// publishes nothing meanwhile: a spare node switched on with an old show used to send that out
// above the cluster's newer one, and every node replaced its show with it.
static void test_behind_until_the_newer_version_is_applied() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock);
  join(air, a, "a", 100);
  join(air, b, "b", 100);
  run(clock, air, 1200);
  TEST_ASSERT_FALSE(a.core.behind());
  TEST_ASSERT_FALSE(b.core.behind());
  a.core.localChange(bigBlob(3000, 1));
  run(clock, air, 40);  // b has heard of it, and has little or none of it
  TEST_ASSERT_TRUE(b.core.behind());
  run(clock, air, 800);
  TEST_ASSERT_TRUE(b.core.behind());  // all here, not applied yet
  TEST_ASSERT_TRUE(applyIfReceived(b));
  TEST_ASSERT_FALSE(b.core.behind());
  TEST_ASSERT_FALSE(a.core.behind());
}

// The app can't use a version (no memory, or it can't read it): the node keeps its own version
// number, so everyone sees it's out of step, and leaves that version alone for kRefuseMs before
// asking again. It used to take the number anyway, and without that asked again every 2 s for ever.
static void test_refused_version_is_not_claimed_and_is_asked_for_again_later() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock);
  join(air, a, "a", 100);
  join(air, b, "b", 100);
  run(clock, air, 1200);
  a.core.localChange(bigBlob(1000, 3));
  run(clock, air, 600);
  Version v;
  std::string blob;
  TEST_ASSERT_TRUE(b.core.takeReceived(v, blob));
  // (O-14) once taken, nothing of the transfer is left held: the blob is the app's copy
  TEST_ASSERT_TRUE(blob.size() >= 1000);
  TEST_ASSERT_TRUE_MESSAGE(b.core.receiveHeld() < 32, std::to_string(b.core.receiveHeld()).c_str());
  b.core.refuse(v);
  TEST_ASSERT_EQUAL(0, b.core.version().counter);
  run(clock, air, 1500);
  TEST_ASSERT_FALSE(a.core.synced());
  TEST_ASSERT_TRUE(b.core.refused(v));
  TEST_ASSERT_TRUE(b.core.behind());
  size_t requests = 0;
  const size_t sentBefore = b.sent.size();
  run(clock, air, 10000);
  for (size_t i = sentBefore; i < b.sent.size(); i++) requests += b.sent[i][3] == static_cast<uint8_t>(Type::Request);
  TEST_ASSERT_EQUAL(0, static_cast<int>(requests));
  TEST_ASSERT_FALSE(b.core.takeReceived(v, blob));
  run(clock, air, kRefuseMs);  // the wait is over: asked for, sent and taken
  TEST_ASSERT_TRUE(applyIfReceived(b));
  TEST_ASSERT_TRUE(b.core.version() == a.core.version());
  run(clock, air, 1500);
  TEST_ASSERT_TRUE(a.core.synced());
}

// A version bigger than the node has memory for is never collected (the buffer for it is what
// crashed members), and the app is told once
static void test_version_too_big_for_memory_is_refused() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock);
  join(air, a, "a", 100);
  join(air, b, "b", 100);
  run(clock, air, 1200);
  b.core.setRoom(500);
  a.core.localChange(bigBlob(3000, 6));
  run(clock, air, 800);
  Version v;
  std::string blob;
  size_t bytes = 0;
  TEST_ASSERT_FALSE(b.core.takeReceived(v, blob));
  TEST_ASSERT_TRUE(b.core.takeTooBig(v, bytes));
  TEST_ASSERT_TRUE(bytes == 3000);
  TEST_ASSERT_FALSE(b.core.takeTooBig(v, bytes));
  TEST_ASSERT_EQUAL(0, b.core.version().counter);
  b.core.setRoom(kMaxBlob);  // memory freed: after the wait it's taken
  run(clock, air, kRefuseMs + 3000);
  TEST_ASSERT_TRUE(applyIfReceived(b));
  TEST_ASSERT_TRUE(b.core.version() == a.core.version());
}

static void test_room_to_apply() {
  TEST_ASSERT_TRUE(roomToApply(2000, 38000, 17000));
  TEST_ASSERT_FALSE(roomToApply(9000, 38000, 17000));  // four times its size and 6 KB doesn't fit
  TEST_ASSERT_FALSE(roomToApply(5000, 38000, 5500));   // enough free, in pieces too small
  TEST_ASSERT_TRUE(roomFor(38000, 17000) == 7964);
  TEST_ASSERT_TRUE(roomToApply(roomFor(38000, 17000), 38000, 17000));
  TEST_ASSERT_FALSE(roomToApply(roomFor(38000, 17000) + 1, 38000, 17000));
  TEST_ASSERT_TRUE(roomFor(4000, 800) == 0);
  TEST_ASSERT_TRUE(roomFor(1000000, 1000000) == kMaxBlob);
}

// More than one frame holds: what's sent says it was cut short, every effect still has its id (so
// its Stop works), and what arrives is whole. Damaged bytes give none of it.
// The fullest Hello there is: the longest name, every battery light, and the leader's claim. With
// the sanitizer build (native-asan) a byte written past the frame stops the run here.
static void test_fullest_hello_fits_its_frame() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock);
  const std::string longName = "a-node-name-that-is-longer-than-thirty-two-characters";
  join(air, a, longName.c_str(), 10);
  join(air, b, "member", 100);
  Health h;
  h.link = Link::Wifi;
  h.wifiRssi = -90;
  h.heapKB = 65535;
  h.resetReason = 255;
  h.crashes = 65535;
  h.updating = true;
  for (int i = 0; i < 12; i++) {
    LightBattery l;
    l.light = static_cast<uint8_t>(240 + i), l.pct = 100, l.cable = true, l.minutes = 65535;
    h.batteries.push_back(l);
  }
  a.core.setHealth(h);
  a.core.setNet(0xFFFFFFFFu, 65535);
  run(clock, air, 3000);
  TEST_ASSERT_TRUE(a.core.isLeader());
  const Member *m = std::as_const(b.core).member(a.id());
  TEST_ASSERT_NOT_NULL(m);
  TEST_ASSERT_EQUAL(32, static_cast<int>(m->name.size()));
  TEST_ASSERT_EQUAL_STRING(longName.substr(0, 32).c_str(), m->name.c_str());
  TEST_ASSERT_EQUAL(12, m->health.batteries.size());  // (the Battery frame: the Hello holds 8)
  TEST_ASSERT_EQUAL(247, m->health.batteries[7].light);
  TEST_ASSERT_EQUAL(65535, m->health.batteries[7].minutes);
  TEST_ASSERT_EQUAL(251, m->health.batteries[11].light);
  TEST_ASSERT_EQUAL(65535, m->health.crashes);
  TEST_ASSERT_TRUE(m->health.updating);
  TEST_ASSERT_TRUE(m->ext);   // the leader's claim came after all of it
  TEST_ASSERT_TRUE(m->lead);
  TEST_ASSERT_TRUE(a.id() == b.core.leader());
}

// A leader that crashes and is back within the 6 s it takes the others to drop it used to be
// handed the lead again (it was first by ID), and ran its just-started state: the look and the
// cue positions were gone. A member that has been running takes the lead and carries on.
static void test_a_leader_that_restarts_does_not_get_the_lead_back() {
  FakeClock clock;
  clock.t = 100000;  // everyone has been up a while
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock), c(0x30, 7, clock);
  join(air, a, "a", 100);
  join(air, b, "b", 100);
  join(air, c, "c", 100);
  run(clock, air, 3000);
  TEST_ASSERT_TRUE(a.core.isLeader());
  air.nodes.erase(std::find(air.nodes.begin(), air.nodes.end(), &a));  // it crashes
  run(clock, air, 2000);
  TEST_ASSERT_EQUAL(2, b.core.members().size());  // b hasn't given up on it yet
  LateClock boot(clock, clock.t);  // and is back: the same node, started just now
  Node again(0x10, 7, boot);
  // Its frame counter carries on from where it was stored, a block ahead, as cluster_link does (a
  // new Core starting at 1 was refused as a replay by the others, so this never heard it)
  again.core.setCounter(a.core.counter() + 1024);
  join(air, again, "a", 100);
  run(clock, air, 4000);
  TEST_ASSERT_EQUAL(1, leaders(air));
  TEST_ASSERT_TRUE(b.core.isLeader());  // the next in line of those that kept running
  TEST_ASSERT_FALSE(again.core.isLeader());
  TEST_ASSERT_TRUE(b.id() == again.core.leader());
  TEST_ASSERT_TRUE(b.id() == c.core.leader());
  run(clock, air, 40000);  // and it stays that way once the restarted node has been up a while
  TEST_ASSERT_EQUAL(1, leaders(air));
  TEST_ASSERT_TRUE(b.core.isLeader());
  // A cold start is as before: everyone has just started, and the lowest ID leads
  FakeClock cold;
  Air air2;
  Node x(0x30, 7, cold), y(0x10, 7, cold);
  join(air2, x, "x", 100);
  join(air2, y, "y", 100);
  run(cold, air2, 3000);
  TEST_ASSERT_TRUE(y.core.isLeader());
}

// A member that hears nobody for a while leads itself, so its lights keep running. When it hears
// the cluster again it follows the leader that had the cluster all along. It used to take the
// lead from it: at once if it had the lower ID, or the second time it dropped out (its claim
// was the newer one, and the newer claim won).
static void test_a_member_that_drops_out_does_not_take_the_lead() {
  FakeClock clock;
  Air air;
  Node a(0x20, 7, clock), b(0x10, 7, clock), c(0x30, 7, clock);
  join(air, a, "a", 100);
  run(clock, air, 2000);
  join(air, b, "b", 100);  // b has the lowest ID, and follows: a leads already
  join(air, c, "c", 100);
  run(clock, air, 4000);
  TEST_ASSERT_TRUE(a.core.isLeader());
  for (int round = 0; round < 3; round++) {
    air.away.insert(&b);
    run(clock, air, 9000);
    TEST_ASSERT_TRUE(b.core.isLeader());  // of itself, alone
    TEST_ASSERT_TRUE(a.core.isLeader());
    TEST_ASSERT_TRUE(a.id() == c.core.leader());
    air.away.erase(&b);
    run(clock, air, 4000);
    TEST_ASSERT_EQUAL(1, leaders(air));
    TEST_ASSERT_TRUE(a.core.isLeader());
    TEST_ASSERT_TRUE(a.id() == b.core.leader());
    TEST_ASSERT_TRUE(a.id() == c.core.leader());
  }
  // The leader that drops out of a cluster of three: the other two elect one, and it keeps the
  // lead when the old leader is heard again (that one led alone meanwhile)
  air.away.insert(&a);
  run(clock, air, 9000);
  TEST_ASSERT_TRUE(b.core.isLeader());
  TEST_ASSERT_TRUE(b.id() == c.core.leader());
  air.away.erase(&a);
  run(clock, air, 4000);
  TEST_ASSERT_EQUAL(1, leaders(air));
  TEST_ASSERT_TRUE(b.core.isLeader());
  TEST_ASSERT_TRUE(b.id() == a.core.leader());
}

// Two nodes only: when the link between them drops both lead alone. The one that led before
// still leads afterwards, however often it happens.
static void test_two_nodes_the_leader_stays_the_leader() {
  FakeClock clock;
  Air air;
  Node a(0x20, 7, clock), b(0x10, 7, clock);
  join(air, a, "a", 100);
  run(clock, air, 2000);
  join(air, b, "b", 100);
  run(clock, air, 4000);
  TEST_ASSERT_TRUE(a.core.isLeader());
  for (int round = 0; round < 3; round++) {
    air.away.insert(&b);
    run(clock, air, 9000);
    TEST_ASSERT_TRUE(a.core.isLeader());
    TEST_ASSERT_TRUE(b.core.isLeader());
    air.away.erase(&b);
    run(clock, air, 4000);
    TEST_ASSERT_EQUAL(1, leaders(air));
    TEST_ASSERT_TRUE(a.core.isLeader());
    TEST_ASSERT_TRUE(a.id() == b.core.leader());
  }
}

// After an update from before 0.19.15 (each node had its own admin password, most of them none),
// the first member to publish its settings replaced everyone's password with its own, a blank
// one included. A password is now only removed when someone removed it.
static void test_a_password_is_only_removed_on_purpose() {
  NodeConfig has, none;
  has.adminPass = "the-venue-password";
  std::string err;
  bool more = false;
  // a member with none publishes: ours stays, and is to go out to the cluster
  TEST_ASSERT_TRUE_MESSAGE(applySharedConfigJson(sharedConfigJson(none), has, err, &more), err.c_str());
  TEST_ASSERT_EQUAL_STRING("the-venue-password", has.adminPass.c_str());
  TEST_ASSERT_TRUE(more);
  // the one with a password publishes: the other takes it
  TEST_ASSERT_TRUE_MESSAGE(applySharedConfigJson(sharedConfigJson(has), none, err, &more), err.c_str());
  TEST_ASSERT_EQUAL_STRING("the-venue-password", none.adminPass.c_str());
  TEST_ASSERT_FALSE(more);
  // removed on one member on purpose: removed on all
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson("{\"clearAdminPass\":true}", none, err), err.c_str());
  TEST_ASSERT_TRUE(none.adminPass.empty());
  TEST_ASSERT_TRUE(none.adminPassCleared);
  TEST_ASSERT_TRUE_MESSAGE(applySharedConfigJson(sharedConfigJson(none), has, err, &more), err.c_str());
  TEST_ASSERT_TRUE(has.adminPass.empty());
  TEST_ASSERT_TRUE(has.adminPassCleared);
  TEST_ASSERT_FALSE(more);
  // set again on one: set on all, and no longer marked removed
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson("{\"adminPass\":\"another-password\"}", has, err), err.c_str());
  TEST_ASSERT_FALSE(has.adminPassCleared);
  TEST_ASSERT_TRUE_MESSAGE(applySharedConfigJson(sharedConfigJson(has), none, err, &more), err.c_str());
  TEST_ASSERT_EQUAL_STRING("another-password", none.adminPass.c_str());
  TEST_ASSERT_FALSE(none.adminPassCleared);
  // the mark is kept with the settings (a backup, a restart)
  NodeConfig cleared, back;
  cleared.adminPassCleared = true;
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(configToJson(cleared, true), back, err), err.c_str());
  TEST_ASSERT_TRUE(back.adminPassCleared);
  // a different password from another member is taken as before: the cluster has one
  NodeConfig other;
  other.adminPass = "a-different-one";
  TEST_ASSERT_TRUE_MESSAGE(applySharedConfigJson(sharedConfigJson(other), has, err, &more), err.c_str());
  TEST_ASSERT_EQUAL_STRING("a-different-one", has.adminPass.c_str());
}

// The last change was made while the leader-to-be was switched off, by a node that isn't here
// now. The leader hasn't got it and nobody served it: the rig ran the leader's old show, and (a
// node that is behind publishes nothing) no change made afterwards was shared either.
static void test_a_version_whose_maker_is_gone_reaches_the_leader() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock), c(0x30, 7, clock), d(0x40, 7, clock);
  join(air, b, "b", 100);
  join(air, c, "c", 100);
  join(air, d, "d", 100);
  run(clock, air, 1500);
  const std::string blob = bigBlob(1200, 3);
  b.core.localChange(blob);
  run(clock, air, 1000);
  TEST_ASSERT_TRUE(applyIfReceived(c));
  TEST_ASSERT_TRUE(applyIfReceived(d));
  air.nodes.erase(std::find(air.nodes.begin(), air.nodes.end(), &b));  // the node that made it is left behind
  join(air, a, "a", 100);  // and the one that was off is switched on: lowest ID, it will lead
  run(clock, air, 16000);
  TEST_ASSERT_TRUE(a.core.isLeader());
  std::string got;
  TEST_ASSERT_TRUE(applyIfReceived(a, &got));
  TEST_ASSERT_TRUE(got == blob);
  TEST_ASSERT_TRUE(a.core.version() == c.core.version());
  // one member served it, not both (c: the lowest ID of those that have it)
  size_t fromC = c.sent.size(), fromD = d.sent.size();
  run(clock, air, 5000);
  TEST_ASSERT_FALSE(a.core.behind());
  (void)fromC, (void)fromD;
}

// Two nodes sending different text under one version number (it could happen when both found
// something to add to the same version at the same moment): the pieces are the same in number
// but not in length, and the longer one's last piece was written past the end of the buffer
// made for the shorter. A receiver now takes one text or the other, whole.
static void test_two_texts_under_one_version_number() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock), twin(0x20, 7, clock);  // twin: the same ID as b
  join(air, a, "a", 100);
  join(air, b, "b", 100);
  join(air, twin, "b", 100);
  run(clock, air, 1500);
  const std::string shorter = bigBlob(3000, 1), longer = bigBlob(3100, 2);
  auto pieces = [](const Node &n) {  // full-size frames: the pieces of a version
    size_t c = 0;
    for (const auto &fr : n.sent) c += fr.size() == kMaxFrame;
    return c;
  };
  b.core.localChange(shorter);
  for (int i = 0; i < 5000 && pieces(b) < 3; i++) {  // a has the first pieces of b's text...
    clock.t += 2;
    for (Node *n : air.nodes) n->core.tick();
  }
  TEST_ASSERT_TRUE(pieces(b) >= 3 && pieces(b) < 14);
  air.nodes.erase(std::find(air.nodes.begin(), air.nodes.end(), &b));  // ...and b goes quiet
  twin.core.localChange(longer);  // the same number, another text, 100 bytes longer
  TEST_ASSERT_TRUE(b.core.version() == twin.core.version());
  run(clock, air, 3000);
  // The twin's pieces fit the holes in number but not in length: none is taken (the last one used
  // to be written 100 bytes past the end), so a has no mix of the two to hand over
  std::string got;
  TEST_ASSERT_FALSE(applyIfReceived(a, &got));
  // and a node that takes another's version stops sending what it was sending as its own
  Node x(0x50, 7, clock), y(0x60, 7, clock);
  Air air2;
  join(air2, x, "x", 100);
  join(air2, y, "y", 100);
  run(clock, air2, 1500);
  x.core.localChange(bigBlob(2000, 4));
  Version other;
  other.counter = 9;
  other.origin = 0x999;
  x.core.setShared(other, bigBlob(2100, 5));  // (as cluster_link does after applying a received one)
  run(clock, air2, 3000);
  std::string gy;  // whatever y gets under that number is the text x holds for it, never x's own change
  if (applyIfReceived(y, &gy)) TEST_ASSERT_TRUE(gy == bigBlob(2100, 5));
}

// A version whose sender loses power halfway: the pieces stop and no member holds it any more.
// The node used to wait for it for good, "behind" and publishing nothing, until it was restarted.
static void test_a_version_that_stops_coming_is_given_up() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock);
  join(air, a, "a", 100);
  join(air, b, "b", 100);
  run(clock, air, 1500);
  b.core.localChange(bigBlob(3000, 1));
  auto pieces = [&] {
    size_t c = 0;
    for (const auto &fr : b.sent) c += fr.size() == kMaxFrame;
    return c;
  };
  for (int i = 0; i < 5000 && pieces() < 3; i++) {
    clock.t += 2;
    for (Node *n : air.nodes) n->core.tick();
  }
  TEST_ASSERT_TRUE(pieces() >= 3 && pieces() < 14);
  air.nodes.erase(std::find(air.nodes.begin(), air.nodes.end(), &b));  // b loses power
  run(clock, air, 4000);
  TEST_ASSERT_TRUE(a.core.behind());  // still waiting for the rest
  run(clock, air, 14000);
  TEST_ASSERT_FALSE(a.core.behind());  // given up: it can publish its own changes again
  TEST_ASSERT_FALSE(applyIfReceived(a));
}

// After a search that found nobody the wired node rests a minute before the next. Once it has
// heard the others again that rest is over: it used to wait the minute every time from then on.
static void test_channel_finder_after_a_rest() {
  ChannelFinder f;
  uint32_t t = 1000;
  bool searched = false;
  for (; t < 90000 && !(searched && !f.searching()); t += 100) {
    f.step(t, true, false, 6);
    searched = searched || f.searching();
  }
  TEST_ASSERT_TRUE(searched && !f.searching());  // one full round, nobody there
  for (int i = 0; i < 50; i++, t += 100) TEST_ASSERT_EQUAL(0, f.step(t, true, true, 6));  // the others turn up on the home channel
  uint8_t go = 0;
  const uint32_t quiet = t;
  for (; t < quiet + 13000 && !go; t += 100) go = f.step(t, true, false, 6);
  TEST_ASSERT_TRUE(go != 0);  // 10 s after they go quiet, not 60
}

// ---- 0.23.0 (batch 5 of the pre-Alpha review) ---------------------------------------------------

// A-62, A-63: commands reach the leader in order even when the first is lost, and the member
// learns what the leader answered (or that it never did)
static void test_controls_in_order_with_their_results() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock);
  join(air, a, "lead", 10);
  join(air, b, "m1", 100);
  run(clock, air, 1500);
  TEST_ASSERT_TRUE(a.core.isLeader());
  std::vector<std::string> ran;
  a.core.onControl = [&](uint64_t, const std::string &cmd) {
    ran.push_back(cmd);
    return cmd == "record" ? 409 : 200;
  };
  std::vector<std::pair<uint16_t, int>> told;
  b.core.onControlResult = [&](uint16_t seq, int code) { told.push_back({seq, code}); };
  // The first command's first two tries are lost; the second waits behind it
  int lose = 2;
  air.drop = [&](const Node *from, const uint8_t *f, size_t) {
    return from == &b && f[3] == static_cast<uint8_t>(Type::Control) && lose-- > 0;
  };
  const uint16_t s1 = b.core.sendControl("master=10");
  run(clock, air, 30);
  const uint16_t s2 = b.core.sendControl("master=20");
  TEST_ASSERT_TRUE(s1 && s2 && s1 != s2);
  TEST_ASSERT_EQUAL(0, ran.size());
  run(clock, air, 300);
  TEST_ASSERT_EQUAL(2, ran.size());
  TEST_ASSERT_EQUAL_STRING("master=10", ran[0].c_str());  // the older one first: the newer value stays
  TEST_ASSERT_EQUAL_STRING("master=20", ran[1].c_str());
  air.drop = nullptr;
  // A refusal comes back with its code
  const uint16_t s3 = b.core.sendControl("record");
  run(clock, air, 50);
  // The leader goes: given up after its tries, and said so
  air.away.insert(&a);
  const uint16_t s4 = b.core.sendControl("go");
  run(clock, air, 1000);
  TEST_ASSERT_EQUAL(4, told.size());
  TEST_ASSERT_TRUE(told[0].first == s1 && told[0].second == 200);
  TEST_ASSERT_TRUE(told[1].first == s2 && told[1].second == 200);
  TEST_ASSERT_TRUE(told[2].first == s3 && told[2].second == 409);
  TEST_ASSERT_TRUE(told[3].first == s4 && told[3].second == 0);
  TEST_ASSERT_EQUAL(4, b.core.controlResults().size());
  TEST_ASSERT_EQUAL(409, b.core.controlResults()[2].code);
  TEST_ASSERT_EQUAL(0, b.core.controlResults()[3].code);
}

// A-123: a member that restarts with its frame counter 65,536 on (any multiple) used to number
// its commands as before, and the leader acknowledged them as already run without running them
// Pairing on another node (0.38.0): the leader turns a member's pairing on, the member answers with
// how it goes, only the member it's for takes it, and a node outside the cluster can't send one
static void test_pairing_at_a_member() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock), c(0x30, 7, clock);
  join(air, a, "lead", 10);
  join(air, b, "m1", 100);
  join(air, c, "m2", 100);
  run(clock, air, 1500);
  std::vector<PairMsg> atA, atB;
  int atC = 0;
  a.core.onPair = [&](const PairMsg &m) { atA.push_back(m); };
  b.core.onPair = [&](const PairMsg &m) {
    atB.push_back(m);
    PairMsg r;
    r.on = m.on;
    r.secondsLeft = 299;
    r.heard = 3;
    r.paired = 2;
    r.why = m.on ? "" : "no room for another light";
    b.core.sendPair(m.from, r);
  };
  c.core.onPair = [&](const PairMsg &) { atC++; };
  PairMsg ask;
  ask.on = true;
  ask.ask = true;
  TEST_ASSERT_TRUE(a.core.sendPair(b.id(), ask));
  TEST_ASSERT_EQUAL(1, atB.size());
  TEST_ASSERT_TRUE(atB[0].on && atB[0].ask);
  TEST_ASSERT_TRUE(atB[0].from == a.id());
  TEST_ASSERT_EQUAL(1, atA.size());
  TEST_ASSERT_TRUE(atA[0].on && !atA[0].ask);
  TEST_ASSERT_TRUE(atA[0].from == b.id());
  TEST_ASSERT_EQUAL(299, atA[0].secondsLeft);
  TEST_ASSERT_EQUAL(3, atA[0].heard);
  TEST_ASSERT_EQUAL(2, atA[0].paired);
  TEST_ASSERT_EQUAL_STRING("", atA[0].why.c_str());
  ask.on = false;
  TEST_ASSERT_TRUE(a.core.sendPair(b.id(), ask));
  TEST_ASSERT_EQUAL(2, atA.size());
  TEST_ASSERT_FALSE(atA[1].on);
  TEST_ASSERT_EQUAL_STRING("no room for another light", atA[1].why.c_str());
  TEST_ASSERT_EQUAL(0, atC);  // not for it
  // only to a member it knows; a node with another key is not heard
  TEST_ASSERT_FALSE(a.core.sendPair(0x123456789abcULL, ask));
  Node x(0x40, 9, clock);
  join(air, x, "stranger", 100);
  x.core.onPair = [&](const PairMsg &) { atC++; };
  TEST_ASSERT_FALSE(x.core.sendPair(b.id(), ask));  // b isn't a member it knows
  TEST_ASSERT_EQUAL(2, atB.size());
}

static void test_a_restarted_member_s_commands_run() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock);
  b.core.setCounter(5000);
  join(air, a, "lead", 10);
  join(air, b, "m1", 100);
  run(clock, air, 1500);
  int ran = 0;
  a.core.onControl = [&](uint64_t, const std::string &) { return ran++, 200; };
  for (int i = 0; i < 3; i++) TEST_ASSERT_TRUE(b.core.sendControl("go"));
  run(clock, air, 100);
  TEST_ASSERT_EQUAL(3, ran);
  // b restarts (the same board, a new run) with its counter stored 65,536 on
  air.nodes.erase(std::find(air.nodes.begin(), air.nodes.end(), &b));
  Node b2(0x20, 7, clock);
  b2.core.setCounter(5000 + 65536);
  join(air, b2, "m1", 100);
  run(clock, air, 2000);
  TEST_ASSERT_TRUE(a.id() == b2.core.leader());
  for (int i = 0; i < 3; i++) TEST_ASSERT_TRUE(b2.core.sendControl("go"));
  run(clock, air, 100);
  TEST_ASSERT_EQUAL(6, ran);
}

// A-65: a node on another frame format is listed, and the one with the newer format neither
// leads nor sends while it hears one on an older format (two clusters used to drive the lights)
static void test_another_format_is_seen_and_the_newer_gives_way() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock), x(0x30, 9, clock);  // x: another cluster
  b.core.setFormat(kFormat + 1);
  x.core.setFormat(kFormat + 1);
  join(air, a, "old", 100);
  join(air, b, "new", 100);
  join(air, x, "other", 100);
  run(clock, air, 3000);
  TEST_ASSERT_EQUAL(0, a.core.members().size());
  const std::vector<OtherFormat> of = a.core.otherFormats();
  TEST_ASSERT_EQUAL(1, of.size());  // b; not x, whose frames don't open
  TEST_ASSERT_TRUE(of[0].id == b.id());
  TEST_ASSERT_EQUAL(kFormat + 1, of[0].format);
  TEST_ASSERT_EQUAL_STRING("new", of[0].name.c_str());
  TEST_ASSERT_FALSE(a.core.yielding());
  TEST_ASSERT_TRUE(a.core.isLeader());  // the old one carries on
  TEST_ASSERT_EQUAL(1, b.core.otherFormats().size());
  TEST_ASSERT_TRUE(b.core.yielding());
  TEST_ASSERT_FALSE(b.core.isLeader());
  Settle s;
  s.start(0);
  TEST_ASSERT_TRUE(roleOf(b.core, s, 20000) == Role::Settling);  // so it sends to no light
  // a recording of a's Hello, sent again, doesn't keep b waiting once a has gone
  std::vector<uint8_t> old;
  for (const auto &f : a.sent)
    if (f[3] == static_cast<uint8_t>(Type::Hello)) old = f;
  air.away.insert(&a);
  run(clock, air, kMemberTimeoutMs + 2000);
  TEST_ASSERT_FALSE(b.core.yielding());
  TEST_ASSERT_EQUAL(0, b.core.otherFormats().size());
  b.core.onFrame(a.mac, old.data(), old.size(), -40);
  TEST_ASSERT_FALSE(b.core.yielding());
  run(clock, air, 2000);
  TEST_ASSERT_TRUE(b.core.isLeader());
}

// A-66: one node sends to a light at each step: its chosen node while it's heard and settled,
// else the leader (also while the chosen one, back, is still listening)
static void test_one_sender_for_a_chosen_light() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock);
  join(air, a, "lead", 10);
  join(air, b, "near", 100);
  run(clock, air, 2000);
  TEST_ASSERT_TRUE(a.core.isLeader());
  auto senders = [&](bool bSettled) {
    int n = 0;
    n += ownerOf(b.id(), a.id(), true, a.core, clock.t) == a.id();  // the leader sends for itself
    n += bSettled && ownerOf(b.id(), b.id(), bSettled, b.core, clock.t) == b.id();
    return n;
  };
  TEST_ASSERT_TRUE(ownerOf(b.id(), a.id(), true, a.core, clock.t) == b.id());
  TEST_ASSERT_EQUAL(1, senders(true));
  TEST_ASSERT_TRUE(ownerOf(0, a.id(), true, a.core, clock.t) == a.id());  // not chosen: the leader
  // b goes: the leader sends after kOwnerQuietMs, not the 6 s it takes to drop b
  air.away.insert(&b);
  run(clock, air, kOwnerQuietMs + 100);
  TEST_ASSERT_NOT_NULL(std::as_const(a.core).member(b.id()));
  TEST_ASSERT_TRUE(ownerOf(b.id(), a.id(), true, a.core, clock.t) == a.id());
  // b is back but still listening: the leader goes on
  air.away.erase(&b);
  b.core.setSettling(true);
  run(clock, air, 1100);
  TEST_ASSERT_TRUE(ownerOf(b.id(), a.id(), true, a.core, clock.t) == a.id());
  TEST_ASSERT_EQUAL(1, senders(false));
  // settled: b takes it
  b.core.setSettling(false);
  run(clock, air, 1100);
  TEST_ASSERT_TRUE(ownerOf(b.id(), a.id(), true, a.core, clock.t) == b.id());
  TEST_ASSERT_EQUAL(1, senders(true));
}

// A-125: every battery light reaches the others with its age; a node from before (no Battery
// frames) gets eight in each Hello in turn, so it sees all of them too
static void test_every_battery_light_arrives() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock), c(0x30, 7, clock);
  join(air, a, "a", 100);
  join(air, b, "b", 100);
  join(air, c, "c", 100);
  Health h;
  h.link = Link::Wifi;
  for (uint8_t i = 0; i < 12; i++) {
    LightBattery l;
    l.light = static_cast<uint8_t>(i + 1), l.pct = static_cast<uint8_t>(40 + i), l.minutes = 100, l.ageS = static_cast<uint16_t>(i * 10);
    h.batteries.push_back(l);
  }
  a.core.setHealth(h);
  // c doesn't hear Battery frames, as firmware before 0.23.0 doesn't
  air.drop = [&](const Node *, const uint8_t *f, size_t) { return f[3] == static_cast<uint8_t>(Type::Battery) && air.to == &c; };
  run(clock, air, 2500);
  std::set<uint8_t> atC;
  for (int i = 0; i < 4; i++) {
    run(clock, air, 1000);
    for (const LightBattery &l : std::as_const(c.core).member(a.id())->health.batteries) atC.insert(l.light);
  }
  TEST_ASSERT_EQUAL(12, atC.size());
  const Member *m = std::as_const(b.core).member(a.id());
  TEST_ASSERT_EQUAL(12, m->health.batteries.size());
  TEST_ASSERT_EQUAL(12, m->health.batteries[11].light);
  TEST_ASSERT_EQUAL(110, m->health.batteries[11].ageS);
  TEST_ASSERT_TRUE(m->batteriesAtMs != 0);
  // Of two readings, the one taken last: 30 s old heard now beats 5 s old heard a minute ago
  TEST_ASSERT_TRUE(fresherBattery(30, 100000, 5, 40000, 100000));
  TEST_ASSERT_FALSE(fresherBattery(30, 100000, 5, 90000, 100000));
}

// A member whose stored counter was wiped (its flash erased, adopted again) counts from 1: the
// others refused it as a replay until they restarted, and with sessions it couldn't hear them
// either. Its Session, echoing theirs with a new session of its own, brings it back; a recording
// of its Session from before doesn't.
static void test_a_wiped_counter_is_heard_again() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock);
  b.core.setCounter(100000);
  join(air, a, "a", 10);
  join(air, b, "b", 100);
  run(clock, air, 2000);
  TEST_ASSERT_EQUAL(1, a.core.members().size());
  std::vector<uint8_t> oldSession;
  for (const auto &f : b.sent)
    if (f[3] == static_cast<uint8_t>(Type::Session)) oldSession = f;
  TEST_ASSERT_FALSE(oldSession.empty());
  air.nodes.erase(std::find(air.nodes.begin(), air.nodes.end(), &b));
  Node b2(0x20, 7, clock);  // counter 1
  join(air, b2, "b", 100);
  run(clock, air, 4000);
  TEST_ASSERT_TRUE(b2.core.counter() > 100000);  // told where to go on from
  TEST_ASSERT_NOT_NULL(std::as_const(a.core).member(b2.id()));
  TEST_ASSERT_NOT_NULL(std::as_const(b2.core).member(a.id()));
  TEST_ASSERT_TRUE(a.id() == b2.core.leader());
  // b's Session from before it was wiped, played back: refused
  const uint32_t before = a.core.rejected();
  a.core.onFrame(b2.mac, oldSession.data(), oldSession.size(), -40);
  TEST_ASSERT_EQUAL(before + 1, a.core.rejected());
}

// A-61: the leader's timing goes out, and a member reads it back
static void test_timing_frames() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock);
  join(air, a, "lead", 10);
  join(air, b, "m", 100);
  run(clock, air, 2000);
  Timing got;
  bool fromLeader = false;
  b.core.onTiming = [&](bool fl, const Timing &t) { got = t, fromLeader = fl; };
  Timing t;
  t.scene = 7, t.sceneLeftMs = 4321;
  for (uint8_t l = 1; l <= kMaxLists; l++) {
    CueTiming c;
    c.list = l, c.cue = static_cast<int16_t>(l * 3), c.follow = l % 2, c.fadeLeftMs = 100000u * l, c.followLeftMs = 7u * l;
    if (l == 4) c.pending = 5, c.pendingLeftMs = 2500;
    t.lists.push_back(c);
  }
  TEST_ASSERT_TRUE(a.core.sendTiming(t));
  TEST_ASSERT_TRUE(fromLeader);
  TEST_ASSERT_EQUAL(7, got.scene);
  TEST_ASSERT_EQUAL(4321, got.sceneLeftMs);
  TEST_ASSERT_EQUAL(kMaxLists, got.lists.size());
  TEST_ASSERT_EQUAL(24, got.lists[7].cue);
  TEST_ASSERT_EQUAL(800000u, got.lists[7].fadeLeftMs);
  TEST_ASSERT_TRUE(got.lists[0].follow);
  TEST_ASSERT_FALSE(got.lists[1].follow);
  TEST_ASSERT_EQUAL(5, got.lists[3].pending);
  TEST_ASSERT_EQUAL(2500, got.lists[3].pendingLeftMs);
  TEST_ASSERT_EQUAL(-1, got.lists[2].pending);
}

static void test_show_state_more_than_fits() {
  ShowState s;
  for (uint8_t g = 1; g <= 32; g++) s.masters.push_back({g, static_cast<uint8_t>(g * 3)});
  for (uint8_t e = 1; e <= 8; e++) {
    ShowState::Fx f;
    f.id = e, f.type = 1, f.periodMs = 2000, f.size = 255, f.spread = 255;
    for (int l = 1; l <= 60; l++) f.lights.push_back(static_cast<uint8_t>(l));
    s.effects.push_back(f);
  }
  for (int l = 1; l <= 200; l++) s.parked.push_back(static_cast<uint8_t>(l));
  uint8_t b[kMaxBody];
  const size_t cap = kMaxBody - (2 * kMaxLists + 5);
  const size_t n = encodeStateMore(s, b, cap);
  TEST_ASSERT_TRUE(n <= cap);
  ShowState back;
  TEST_ASSERT_TRUE(decodeStateMore(b, n, back));
  TEST_ASSERT_TRUE(back.more);
  TEST_ASSERT_TRUE(back.cut);
  TEST_ASSERT_EQUAL(32, static_cast<int>(back.masters.size()));
  TEST_ASSERT_EQUAL(96, back.masters[31].level);
  TEST_ASSERT_EQUAL(8, static_cast<int>(back.effects.size()));  // every one can be stopped
  TEST_ASSERT_TRUE(back.effects[0].lightsKnown);                // the first's lights fitted
  TEST_ASSERT_EQUAL(60, static_cast<int>(back.effects[0].lights.size()));
  TEST_ASSERT_FALSE(back.effects[7].lightsKnown);               // the last's didn't
  TEST_ASSERT_EQUAL(8, back.effects[7].id);
  TEST_ASSERT_TRUE(back.parked.size() < 200);
  // through a real frame as well
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), m(0x20, 7, clock);
  join(air, a, "lead", 10);
  join(air, m, "m1", 100);
  run(clock, air, 1500);
  ShowState got;
  m.core.onState = [&](bool, const ShowState &x) { got = x; };
  TEST_ASSERT_TRUE(a.core.sendState(s));
  TEST_ASSERT_TRUE(got.more);
  TEST_ASSERT_TRUE(got.cut);
  TEST_ASSERT_EQUAL(8, static_cast<int>(got.effects.size()));
  // damaged: cut off anywhere, it's refused whole and the state keeps what it had. (Each cut is a
  // block of exactly that size, so in the sanitizer build a read past it stops the run; and the
  // result is asserted: this loop used to pass with every length check removed.)
  for (size_t k = 0; k < n; k++) {
    const std::vector<uint8_t> cutOff(b, b + k);
    ShowState d;
    d.parked = {7};
    TEST_ASSERT_FALSE(decodeStateMore(cutOff.data(), cutOff.size(), d));
    TEST_ASSERT_FALSE(d.more);
    TEST_ASSERT_EQUAL(1, static_cast<int>(d.parked.size()));
  }
  ShowState none;
  TEST_ASSERT_FALSE(decodeStateMore(b, 0, none));
  TEST_ASSERT_EQUAL(0, encodeStateMore(s, b, 3));
}

// ---- edge paths (batch 9 of the pre-Alpha review) -------------------------------------------------

// T-12: a member table holds kMaxMembers others. Seventeen nodes fill every table exactly, and agree
// on one leader. An eighteenth, with the lowest ID of all, joins later: nobody has room to list it,
// it lists sixteen of the seventeen, and it doesn't take the lead (it has just started; the others
// have been running).
static void test_member_table_full() {
  FakeClock clock;
  clock.t = 100000;  // everyone has been up a while
  Air air;
  std::vector<std::unique_ptr<Node>> nodes;
  for (uint8_t i = 0; i <= kMaxMembers; i++) {
    nodes.push_back(std::unique_ptr<Node>(new Node(static_cast<uint8_t>(0x10 + i), 7, clock)));
    join(air, *nodes.back(), "n", 100);
  }
  run(clock, air, 3000);
  const Node &first = *nodes[0];  // the lowest ID
  TEST_ASSERT_EQUAL(1, leaders(air));
  TEST_ASSERT_TRUE(first.core.isLeader());
  for (const auto &n : nodes) {
    TEST_ASSERT_EQUAL(kMaxMembers, n->core.members().size());
    TEST_ASSERT_TRUE(first.id() == n->core.leader());
  }
  LateClock fresh(clock, clock.t);  // started just now
  Node late(0x08, 7, fresh);
  join(air, late, "late", 100);
  run(clock, air, 4000);
  TEST_ASSERT_EQUAL(kMaxMembers, late.core.members().size());  // seventeen heard, sixteen listed
  TEST_ASSERT_EQUAL(1, leaders(air));
  TEST_ASSERT_TRUE(first.core.isLeader());
  TEST_ASSERT_FALSE(late.core.isLeader());
  for (const auto &n : nodes) {
    TEST_ASSERT_EQUAL(kMaxMembers, n->core.members().size());
    TEST_ASSERT_NULL(std::as_const(n->core).member(late.id()));  // no room for it
  }
  // Every node that lists the leader names it (the late one may not have room for it)
  for (Node *n : air.nodes)
    if (n != &first && std::as_const(n->core).member(first.id())) {
      TEST_ASSERT_TRUE(first.id() == n->core.leader());
    }
}

// T-12: two members edit at the same moment, so both versions have the same counter. The higher
// origin is the newer: every node ends on it, the winner never takes the other, and the loser
// takes the winner's (its own edit is replaced, as any older version is: nothing says it was lost).
static void test_same_counter_two_origins() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock), c(0x30, 7, clock);
  join(air, a, "a", 100);
  join(air, b, "b", 100);
  join(air, c, "c", 100);
  run(clock, air, 1500);
  const std::string fromA = bigBlob(1000, 1), fromB = bigBlob(1100, 2);
  a.core.localChange(fromA);
  b.core.localChange(fromB);
  TEST_ASSERT_EQUAL(1, a.core.version().counter);
  TEST_ASSERT_EQUAL(1, b.core.version().counter);
  const Version winner = b.core.version();  // b's ID is the higher
  TEST_ASSERT_TRUE(a.core.version() < winner);
  std::map<const Node *, std::string> held = {{&a, fromA}, {&b, fromB}, {&c, ""}};
  std::map<const Node *, std::vector<Version>> took;
  for (int i = 0; i < 50; i++) {  // the app applies whatever arrives
    run(clock, air, 100);
    for (Node *n : air.nodes) {
      Version v;
      std::string blob;
      if (!n->core.takeReceived(v, blob)) continue;
      took[n].push_back(v);
      held[n] = blob;
      n->core.setShared(v, blob);
    }
  }
  run(clock, air, 1500);
  for (Node *n : air.nodes) {
    TEST_ASSERT_TRUE(n->core.version() == winner);
    TEST_ASSERT_TRUE(held[n] == fromB);
    TEST_ASSERT_TRUE(n->core.synced());
    TEST_ASSERT_FALSE(n->core.behind());
  }
  TEST_ASSERT_TRUE(took[&b].empty());
  TEST_ASSERT_FALSE(took[&a].empty());
  TEST_ASSERT_TRUE(took[&a].back() == winner);
}

// T-12: a version of exactly kMaxBlob arrives whole. One byte more is refused at its first piece and
// the app is told; it isn't asked for again while it's refused (it used to be dropped without a
// word, asked for every 2 s and sent whole each time).
static void test_blob_at_limit() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock);
  join(air, a, "a", 100);
  join(air, b, "b", 100);
  run(clock, air, 1500);
  const std::string full = bigBlob(kMaxBlob, 7);
  a.core.localChange(full);
  std::string got;
  bool done = false;
  for (int i = 0; i < 20 && !done; i++) {  // 307 pieces, about 2.5 s
    run(clock, air, 500);
    done = applyIfReceived(b, &got);
  }
  TEST_ASSERT_TRUE(done);
  TEST_ASSERT_EQUAL(kMaxBlob, got.size());
  TEST_ASSERT_TRUE(got == full);
  TEST_ASSERT_TRUE(b.core.version() == a.core.version());
  const Version had = b.core.version();
  a.core.localChange(bigBlob(kMaxBlob + 1, 8));
  run(clock, air, 500);
  Version v;
  size_t bytes = 0;
  TEST_ASSERT_FALSE(applyIfReceived(b));
  TEST_ASSERT_TRUE(b.core.takeTooBig(v, bytes));
  TEST_ASSERT_TRUE(v == a.core.version());
  TEST_ASSERT_EQUAL(kMaxBlob + 1, bytes);
  TEST_ASSERT_FALSE(b.core.takeTooBig(v, bytes));  // once
  TEST_ASSERT_TRUE(b.core.version() == had);
  TEST_ASSERT_TRUE(b.core.refused(v));
  TEST_ASSERT_TRUE(b.core.behind());  // out of step, and seen to be
  TEST_ASSERT_TRUE_MESSAGE(b.core.receiveHeld() < 32, std::to_string(b.core.receiveHeld()).c_str());  // nothing collected
  const size_t sentBefore = b.sent.size();
  run(clock, air, 10000);
  size_t requests = 0;
  for (size_t i = sentBefore; i < b.sent.size(); i++) requests += b.sent[i][3] == static_cast<uint8_t>(Type::Request);
  TEST_ASSERT_EQUAL(0, static_cast<int>(requests));
  TEST_ASSERT_FALSE(applyIfReceived(b));
}

// T-26: the type is in the nonce, so a genuine frame relabelled as another type doesn't open. The
// frame is sealed here as b seals one, at a counter a hasn't had from b, and only its type byte is
// changed (the replay test above changes the counter too).
static void test_type_is_authenticated() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock);
  join(air, a, "a", 100);
  join(air, b, "b", 100);
  run(clock, air, 1500);
  TEST_ASSERT_NOT_NULL(std::as_const(a.core).member(b.id()));
  int calls = 0;
  a.core.onOutput = [&](bool, bool, const LightValue *, size_t) { calls++; };
  a.core.onState = [&](bool, const ShowState &) { calls++; };
  a.core.onTiming = [&](bool, const Timing &) { calls++; };
  a.core.onInput = [&](const InputMsg &) { calls++; };
  a.core.onControl = [&](uint64_t, const std::string &) { return calls++, 200; };
  const uint32_t counter = b.core.counter() + 1000;
  const uint8_t body[10] = {0, 1, 5, 200, 1, 2, 3, 4, 0, 0};  // Output: flags, count, light 5's eight bytes
  std::vector<uint8_t> genuine(kHeader + sizeof(body) + kTag);
  {
    uint8_t nonce[13] = {0};
    memcpy(nonce, b.mac, 6);  // b's ID
    for (int i = 0; i < 4; i++) nonce[6 + i] = static_cast<uint8_t>(counter >> (24 - 8 * i));
    nonce[10] = static_cast<uint8_t>(Type::Output);
    genuine[0] = kMagic0, genuine[1] = kMagic1, genuine[2] = kFormat, genuine[3] = nonce[10];
    memcpy(genuine.data() + 4, nonce + 6, 4);
    TEST_ASSERT_TRUE(b.crypto.seal(nonce, body, sizeof(body), genuine.data() + kHeader));
  }
  const uint32_t before = a.core.rejected();
  const Type others[] = {Type::Hello, Type::Chunk,   Type::Request, Type::State,  Type::Input,
                         Type::Control, Type::Ack, Type::Session, Type::Timing, Type::Battery};
  for (Type t : others) {
    std::vector<uint8_t> f = genuine;
    f[3] = static_cast<uint8_t>(t);
    a.core.onFrame(b.mac, f.data(), f.size(), -40);
  }
  TEST_ASSERT_EQUAL(before + 10, a.core.rejected());
  TEST_ASSERT_EQUAL(0, calls);
  // The frame as sealed is taken (so it was genuine)
  a.core.onFrame(b.mac, genuine.data(), genuine.size(), -40);
  TEST_ASSERT_EQUAL(before + 10, a.core.rejected());
  TEST_ASSERT_EQUAL(1, calls);
  b.core.setCounter(counter + 1);
}

// T-26: settings stored and read back give the same shared text, so the same hash: a node doesn't
// publish a new version of settings that haven't changed (after a restart, say). A member that takes
// them publishes the same text too.
static void test_shared_json_is_stable() {
  NodeConfig c1;
  c1.sendMs = 70;
  c1.aputureSpeed = 30, c1.bulbSpeed = 40;
  c1.otaAutoCheck = true;
  c1.tz = "EST5EDT";
  c1.pairGroup = 3;
  c1.adminPass = "front-of-house";
  c1.apiToken = "companion-desk";
  c1.clusterApPass = "stage-left-door";
  c1.hasMeshKey = true;
  c1.meshKey[0] = 1, c1.meshKey[3] = 4;
  c1.hasSidusKeys = true;
  c1.sidusNetKey[0] = 1, c1.sidusAppKey[0] = 2, c1.sidusIv = 5;
  useSidusAddr(c1, 9);
  useSidusAddr(c1, 4);
  TEST_ASSERT_TRUE(addLight(c1, 5));
  const uint8_t dk[16] = {3};
  const uint8_t ap = addAputureLight(c1, 0x0104, 2, dk, "00a1b2c3");
  TEST_ASSERT_TRUE(ap != 0);
  c1.fixtures[0].speed = 40;
  c1.fixtures[0].whiteRgb = true;
  c1.fixtures[0].rgbWhite[1] = 200;
  c1.fixtures[0].sentBy = 0x246f28000020ull;
  c1.fixtures[1].kelvin = 3200;
  c1.fixtures[1].sidusRgb = true;
  GroupConfig g;
  g.id = 3;
  g.name = "front";
  g.lights = {5, ap};
  c1.groups.push_back(g);
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(validateConfig(c1, err), err.c_str());
  NodeConfig c2;
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(configToJson(c1, true), c2, err), err.c_str());
  const std::string s1 = sharedConfigJson(c1), s2 = sharedConfigJson(c2);
  TEST_ASSERT_FALSE(s1.empty());
  TEST_ASSERT_TRUE(s1.find("\"sendMs\":70") != std::string::npos);
  TEST_ASSERT_EQUAL_STRING(s1.c_str(), s2.c_str());
  TEST_ASSERT_EQUAL_UINT32(cluster::hash(s1), cluster::hash(s2));
  NodeConfig member;
  TEST_ASSERT_TRUE_MESSAGE(applySharedConfigJson(s1, member, err), err.c_str());
  TEST_ASSERT_EQUAL_STRING(s1.c_str(), sharedConfigJson(member).c_str());
}

// ---- The cluster link over the network (0.36.0) ----

void test_net_wrap_unwrap() {
  const uint8_t mac[6] = {0x20, 0x50, 0x0d, 0x4e, 0xaa, 0x34};
  uint8_t frame[40];
  for (size_t i = 0; i < sizeof frame; i++) frame[i] = static_cast<uint8_t>(i * 7);
  uint8_t pkt[cluster_net::kPrefix + 250];
  const size_t n = cluster_net::wrap(mac, frame, sizeof frame, pkt);
  TEST_ASSERT_EQUAL(cluster_net::kPrefix + sizeof frame, n);
  const uint8_t *m, *f;
  size_t fl;
  TEST_ASSERT_TRUE(cluster_net::unwrap(pkt, n, 250, m, f, fl));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(mac, m, 6);
  TEST_ASSERT_EQUAL(sizeof frame, fl);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(frame, f, sizeof frame);
  // Not ours, too short, too long
  pkt[0] ^= 1;
  TEST_ASSERT_FALSE(cluster_net::unwrap(pkt, n, 250, m, f, fl));
  pkt[0] ^= 1;
  TEST_ASSERT_FALSE(cluster_net::unwrap(pkt, cluster_net::kPrefix + 3, 250, m, f, fl));
  TEST_ASSERT_FALSE(cluster_net::unwrap(pkt, n, sizeof frame - 1, m, f, fl));
}

void test_net_parse_peers() {
  std::vector<uint32_t> p;
  TEST_ASSERT_TRUE(cluster_net::parsePeers("10.10.0.164, 10.10.0.208;10.10.0.164", p));
  TEST_ASSERT_EQUAL(2, p.size());  // the repeat once
  TEST_ASSERT_EQUAL_HEX32(0x0A0A00A4, p[0]);
  TEST_ASSERT_EQUAL_HEX32(0x0A0A00D0, p[1]);
  TEST_ASSERT_TRUE(cluster_net::parsePeers("", p));
  TEST_ASSERT_EQUAL(0, p.size());
  p = {1};
  for (const char *bad : {"10.0.0", "10.0.0.256", "10.0.0.1.2", "a.b.c.d", "0.0.0.0", "10.0.0.1x", "1234.0.0.1"}) {
    TEST_ASSERT_FALSE_MESSAGE(cluster_net::parsePeers(bad, p), bad);
    TEST_ASSERT_EQUAL_MESSAGE(1, p.size(), bad);  // left as it was
  }
}

// The same frame by ESP-NOW and over the network: taken once
void test_net_dedupe() {
  cluster_net::Dedupe d;
  TEST_ASSERT_FALSE(d.seen(1, 100, 3));
  TEST_ASSERT_TRUE(d.seen(1, 100, 3));
  TEST_ASSERT_FALSE(d.seen(2, 100, 3));  // another sender
  TEST_ASSERT_FALSE(d.seen(1, 101, 3));  // its next frame
  // It remembers the last few dozen: an old one drops out after enough new ones
  for (uint32_t c = 200; c < 300; c++) TEST_ASSERT_FALSE(d.seen(1, c, 3));
  TEST_ASSERT_FALSE(d.seen(1, 100, 3));
}

void test_net_peers_expire() {
  cluster_net::Peers p;
  p.heard(0x0A0A00A4, 1000);
  p.heard(0x0A0A00D0, 2000);
  TEST_ASSERT_EQUAL(2, p.live(3000).size());
  TEST_ASSERT_EQUAL(1, p.live(1000 + cluster_net::kPeerMs).size());  // the first unheard for a minute
  p.heard(0x0A0A00A4, 50000);
  TEST_ASSERT_EQUAL(2, p.live(55000).size());
  // At most kMaxPeers: the one heard longest ago goes
  for (uint32_t i = 0; i < 20; i++) p.heard(0x0A000001 + i, 60000 + i);
  TEST_ASSERT_EQUAL(cluster_net::kMaxPeers, p.live(60030).size());
}

// Two members whose frames go both ways, by ESP-NOW and over the network, wrapped and unwrapped
// as cluster_link does, each copy past the same Dedupe: they agree on a leader, a change reaches
// the other, and no copy is counted as a replay.
void test_net_link_joins_two_members() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock);
  join(air, a, "c23c", 50);
  join(air, b, "aa34", 100);
  std::map<const Node *, cluster_net::Dedupe> dd;
  air.drop = [&](const Node *from, const uint8_t *f, size_t n) {
    Node *to = const_cast<Node *>(air.to);
    uint8_t pkt[cluster_net::kPrefix + kMaxFrame];
    const size_t len = cluster_net::wrap(from->mac, f, n, pkt);
    for (int copy = 0; copy < 2; copy++) {
      const uint8_t *m, *fr;
      size_t fl;
      TEST_ASSERT_TRUE(cluster_net::unwrap(pkt, len, kMaxFrame, m, fr, fl));
      uint32_t ctr;
      memcpy(&ctr, fr + 4, 4);
      if (dd[to].seen(macId(m), ctr, fr[3])) continue;
      to->core.onFrame(m, fr, fl, 0);
    }
    return true;  // (delivered here)
  };
  run(clock, air, 1500);
  TEST_ASSERT_EQUAL(1, a.core.members().size());
  TEST_ASSERT_EQUAL(1, b.core.members().size());
  TEST_ASSERT_TRUE(a.core.isLeader());
  TEST_ASSERT_FALSE(b.core.isLeader());
  a.core.localChange("fourteen lights");
  run(clock, air, 3000);
  TEST_ASSERT_TRUE(applyIfReceived(b));
  TEST_ASSERT_TRUE(a.core.version() == b.core.version());
  TEST_ASSERT_EQUAL(0, a.core.rejected());
  TEST_ASSERT_EQUAL(0, b.core.rejected());
}

// ---- firmware over the cluster link (0.39.0, aether/fw_link.h) ----------------------------------

// Stands in for SHA-256: 32 bytes that change with every byte and its place
struct FakeHash : fw_link::Hash {
  uint64_t h[4] = {0};
  void begin() override { h[0] = 1469598103934665603ull, h[1] = 7, h[2] = 0x9E3779B97F4A7C15ull, h[3] = 0; }
  void update(const uint8_t *b, size_t n) override {
    for (size_t i = 0; i < n; i++) {
      h[0] = (h[0] ^ b[i]) * 1099511628211ull;
      h[1] = h[1] * 31 + b[i] + h[0];
      h[2] ^= h[1] + (h[2] << 6) + (h[2] >> 2);
      h[3]++;
    }
  }
  void finish(uint8_t out[32]) override {
    for (int k = 0; k < 4; k++)
      for (int i = 0; i < 8; i++) out[8 * k + i] = static_cast<uint8_t>(h[k] >> (8 * i));
  }
};

static void fakeSha(const std::vector<uint8_t> &img, uint8_t out[32]) {
  FakeHash h;
  h.begin();
  h.update(img.data(), img.size());
  h.finish(out);
}

// The app slot: what was written, and how it ended
struct MemSink : fw_link::Sink {
  std::vector<uint8_t> data;
  uint32_t size = 0;
  int begun = 0, finished = 0, aborted = 0;
  std::string beginErr;
  std::string begin(uint32_t n) override {
    if (!beginErr.empty()) return beginErr;
    begun++;
    size = n;
    data.clear();
    return "";
  }
  std::string write(const uint8_t *b, size_t n) override {
    TEST_ASSERT_TRUE(data.size() + n <= size);  // never past what it made room for
    data.insert(data.end(), b, b + n);
    return "";
  }
  std::string finish() override {
    TEST_ASSERT_EQUAL(size, data.size());
    finished++;
    return "";
  }
  void abort() override { aborted++; }
};

// A node's two ends: sending its own firmware, and taking another's
struct FwEnd {
  FakeHash hash;
  MemSink sink;
  const std::vector<uint8_t> *img;
  uint32_t transfer = 0x1234;  // each offer its own number, as on a node
  fw_link::Sender tx;
  fw_link::Receiver rx;
  FwEnd(Node &n, const Clock &clock, const std::vector<uint8_t> &image, const char *fw = "0.38.0 Alpha", const char *board = "esp32dev")
      : img(&image),
        tx(clock, [&n](const uint8_t *b, size_t k) { return n.core.sendFw(b, k); },
           [this](uint32_t off, uint8_t *buf, size_t k) {
             if (off + k > img->size()) return false;
             memcpy(buf, img->data() + off, k);
             return true;
           }),
        rx(clock, [&n](const uint8_t *b, size_t k) { return n.core.sendFw(b, k); }, sink, hash) {
    tx.setSelf(n.id());
    rx.setSelf(n.id(), board, fw);
    n.core.onFw = [this](uint64_t from, const uint8_t *b, size_t k) {
      tx.onFrame(from, b, k);
      rx.onFrame(from, b, k);
    };
  }
  std::string offer(uint64_t to, const char *fw = "0.39.0 Alpha", const char *board = "esp32dev", bool badSha = false) {
    uint8_t sha[32];
    fakeSha(*img, sha);
    if (badSha) sha[5] ^= 1;
    return tx.start(to, transfer++, static_cast<uint32_t>(img->size()), sha, board, fw);
  }
};

static std::vector<uint8_t> image(size_t n) {
  std::vector<uint8_t> v(n);
  uint32_t x = 12345;
  for (uint8_t &c : v) x = x * 1103515245u + 12345u, c = static_cast<uint8_t>(x >> 16);
  return v;
}

// Every node and end for `ms`, in 2 ms steps
static void runFw(FakeClock &clock, Air &air, std::vector<FwEnd *> ends, uint32_t ms) {
  for (uint32_t t = 0; t < ms; t += 2) {
    clock.t += 2;
    for (Node *n : air.nodes) n->core.tick();
    for (FwEnd *e : ends) e->tx.tick(), e->rx.tick();
  }
}

// Runs until the sender is done, or failed, or `ms` have gone
static void runUntilEnded(FakeClock &clock, Air &air, std::vector<FwEnd *> ends, FwEnd &sender, uint32_t ms) {
  for (uint32_t t = 0; t < ms && sender.tx.busy(); t += 20) runFw(clock, air, ends, 20);
}

static void test_firmware_over_the_link() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock), c(0x30, 7, clock);
  join(air, a, "lead", 10);
  join(air, b, "m1", 100);
  join(air, c, "m2", 100);
  run(clock, air, 1500);
  const std::vector<uint8_t> img = image(91 * fw_link::kChunk + 77);  // (a short last chunk)
  FwEnd ea(a, clock, img, "0.39.0 Alpha"), eb(b, clock, img), ec(c, clock, img);
  const uint32_t start = clock.t;
  TEST_ASSERT_EQUAL_STRING("", ea.offer(b.id()).c_str());
  TEST_ASSERT_TRUE(ea.tx.progress().state == fw_link::State::Moving);  // b took the offer at once
  TEST_ASSERT_TRUE(eb.rx.busy());
  TEST_ASSERT_EQUAL_STRING("this node is sending its firmware already", ea.offer(c.id()).c_str());
  runFw(clock, air, {&ea, &eb, &ec}, 100);
  const uint32_t part = eb.rx.progress().done;
  TEST_ASSERT_TRUE(part > 0 && part < img.size());
  TEST_ASSERT_TRUE(ea.tx.progress().done > 0 && ea.tx.progress().done <= part);  // the sender knows from the asks
  runUntilEnded(clock, air, {&ea, &eb, &ec}, ea, 10000);
  TEST_ASSERT_TRUE(ea.tx.progress().state == fw_link::State::Done);
  TEST_ASSERT_TRUE(eb.rx.installed());
  TEST_ASSERT_EQUAL(1, eb.sink.finished);
  TEST_ASSERT_EQUAL(0, eb.sink.aborted);
  TEST_ASSERT_TRUE(eb.sink.data == img);
  TEST_ASSERT_EQUAL_STRING("0.39.0 Alpha", eb.rx.progress().fw.c_str());
  TEST_ASSERT_EQUAL(img.size(), ea.tx.progress().done);
  TEST_ASSERT_EQUAL(0, eb.rx.held());  // the window's memory is given back
  // Nothing lost: each chunk once, paced (one every kGapMs at most)
  const uint32_t count = fw_link::chunkCount(static_cast<uint32_t>(img.size()));
  TEST_ASSERT_EQUAL(count, ea.tx.chunksSent());
  TEST_ASSERT_TRUE(clock.t - start >= (count - fw_link::kBurst) * fw_link::kGapMs);
  // The other member took nothing, and the link carried on: Hellos still heard both ways
  TEST_ASSERT_TRUE(ec.rx.progress().state == fw_link::State::Idle);
  TEST_ASSERT_EQUAL(0, ec.sink.begun);
  TEST_ASSERT_NOT_NULL(a.core.member(b.id()));
  TEST_ASSERT_NOT_NULL(b.core.member(a.id()));
}

static void test_firmware_over_a_lossy_link() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock);
  join(air, a, "lead", 10);
  join(air, b, "m1", 100);
  run(clock, air, 1500);
  const std::vector<uint8_t> img = image(150 * fw_link::kChunk + 5);
  FwEnd ea(a, clock, img, "0.39.0 Alpha"), eb(b, clock, img);
  air.dropEvery = 4;  // a quarter of every frame lost, both ways: chunks, asks, the offer, the answers
  TEST_ASSERT_EQUAL_STRING("", ea.offer(b.id()).c_str());
  runUntilEnded(clock, air, {&ea, &eb}, ea, 60000);
  TEST_ASSERT_TRUE(eb.rx.installed());
  TEST_ASSERT_TRUE(eb.sink.data == img);  // in order, whole, despite the gaps
  TEST_ASSERT_EQUAL(0, eb.sink.aborted);
  TEST_ASSERT_TRUE(ea.tx.chunksSent() > fw_link::chunkCount(static_cast<uint32_t>(img.size())));  // the gaps were sent again
  // Its answer can be lost too: it says it three times, and the sender ends Done (or, every copy
  // lost, says it can't tell). It never says it failed.
  runFw(clock, air, {&ea, &eb}, 1000);
  TEST_ASSERT_TRUE(ea.tx.progress().state == fw_link::State::Done || ea.tx.progress().state == fw_link::State::Checking);
}

static void test_firmware_after_a_run_of_lost_chunks() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock);
  join(air, a, "lead", 10);
  join(air, b, "m1", 100);
  run(clock, air, 1500);
  const std::vector<uint8_t> img = image(60 * fw_link::kChunk);
  FwEnd ea(a, clock, img, "0.39.0 Alpha"), eb(b, clock, img);
  // The first 30 chunks to go out are lost (a burst of interference): asked for again after a pause
  int lost = 0;
  air.drop = [&](const Node *from, const uint8_t *, size_t n) { return from == &a && n > 200 && lost++ < 30; };
  TEST_ASSERT_EQUAL_STRING("", ea.offer(b.id()).c_str());
  runFw(clock, air, {&ea, &eb}, 200);
  TEST_ASSERT_EQUAL(0, eb.rx.progress().done);
  TEST_ASSERT_TRUE(eb.rx.busy());
  runUntilEnded(clock, air, {&ea, &eb}, ea, 30000);
  TEST_ASSERT_TRUE(ea.tx.progress().state == fw_link::State::Done);
  TEST_ASSERT_TRUE(eb.sink.data == img);
  TEST_ASSERT_TRUE(lost >= 30);
}

static void test_firmware_with_a_bad_hash_is_not_installed() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock);
  join(air, a, "lead", 10);
  join(air, b, "m1", 100);
  run(clock, air, 1500);
  const std::vector<uint8_t> img = image(40 * fw_link::kChunk);
  FwEnd ea(a, clock, img, "0.39.0 Alpha"), eb(b, clock, img);
  TEST_ASSERT_EQUAL_STRING("", ea.offer(b.id(), "0.39.0 Alpha", "esp32dev", true).c_str());
  runUntilEnded(clock, air, {&ea, &eb}, ea, 10000);
  TEST_ASSERT_FALSE(eb.rx.installed());
  TEST_ASSERT_TRUE(eb.rx.progress().state == fw_link::State::Failed);
  TEST_ASSERT_EQUAL(0, eb.sink.finished);  // never made the boot image
  TEST_ASSERT_EQUAL(1, eb.sink.aborted);   // what was written is thrown away: it keeps its firmware
  TEST_ASSERT_TRUE(ea.tx.progress().state == fw_link::State::Failed);
  TEST_ASSERT_TRUE(ea.tx.progress().why.find("SHA-256") != std::string::npos);  // the sender's page says why
  TEST_ASSERT_EQUAL(0, eb.rx.held());
}

static void test_firmware_refused_by_the_member() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock);
  join(air, a, "lead", 10);
  join(air, b, "m1", 100);
  run(clock, air, 1500);
  const std::vector<uint8_t> img = image(10 * fw_link::kChunk);
  FwEnd ea(a, clock, img, "0.39.0 Alpha", "wt32-eth01"), eb(b, clock, img);
  auto refused = [&](const char *fw, const char *board, const char *why) {
    TEST_ASSERT_EQUAL_STRING("", ea.offer(b.id(), fw, board).c_str());
    runUntilEnded(clock, air, {&ea, &eb}, ea, 2000);
    TEST_ASSERT_TRUE(ea.tx.progress().state == fw_link::State::Failed);
    TEST_ASSERT_EQUAL_STRING(why, ea.tx.progress().why.c_str());
    TEST_ASSERT_TRUE(eb.rx.progress().state == fw_link::State::Failed);
    TEST_ASSERT_EQUAL(0, eb.sink.begun);
    TEST_ASSERT_EQUAL(0, ea.tx.chunksSent());
  };
  refused("0.39.0 Alpha", "wt32-eth01", "that firmware is for the wt32-eth01 board, and the member is a esp32dev");
  refused("0.38.0 Alpha", "esp32dev", "the member has 0.38.0 Alpha already, and that is 0.38.0 Alpha");
  refused("0.37.2 Alpha", "esp32dev", "the member has 0.38.0 Alpha already, and that is 0.37.2 Alpha");
  eb.sink.beginErr = "it couldn't start the update (no partition)";
  refused("0.39.0 Alpha", "esp32dev", "it couldn't start the update (no partition)");
  eb.sink.beginErr.clear();
  // A node of another cluster can't offer anything: its frames don't open
  Node x(0x40, 9, clock);
  join(air, x, "stranger", 100);
  FwEnd ex(x, clock, img, "0.40.0 Alpha");
  run(clock, air, 1500);
  TEST_ASSERT_EQUAL_STRING("", ex.offer(b.id(), "0.40.0 Alpha").c_str());
  runUntilEnded(clock, air, {&ex, &eb}, ex, 12000);
  TEST_ASSERT_TRUE(ex.tx.progress().state == fw_link::State::Failed);
  TEST_ASSERT_EQUAL(0, eb.sink.begun);
}

static void test_firmware_to_a_member_on_older_firmware() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock);
  join(air, a, "lead", 10);
  join(air, b, "m1", 100);
  run(clock, air, 1500);
  const std::vector<uint8_t> img = image(10 * fw_link::kChunk);
  FwEnd ea(a, clock, img, "0.39.0 Alpha");  // b has none: firmware from before 0.39.0 ignores the frame type
  const size_t before = a.sent.size();
  TEST_ASSERT_EQUAL_STRING("", ea.offer(b.id()).c_str());
  runFw(clock, air, {&ea}, fw_link::kOfferMs - 100);
  TEST_ASSERT_TRUE(ea.tx.progress().state == fw_link::State::Offering);
  runFw(clock, air, {&ea}, 200);
  TEST_ASSERT_TRUE(ea.tx.progress().state == fw_link::State::Failed);
  TEST_ASSERT_TRUE(ea.tx.progress().why.find("before 0.39.0") != std::string::npos);
  TEST_ASSERT_EQUAL(0, ea.tx.chunksSent());
  TEST_ASSERT_TRUE(a.sent.size() - before < 40);  // an offer a second, and its Hellos: no flood
  TEST_ASSERT_NOT_NULL(b.core.member(a.id()));     // and the cluster carried on
}

static void test_firmware_sender_goes_quiet_or_cancels() {
  FakeClock clock;
  Air air;
  Node a(0x10, 7, clock), b(0x20, 7, clock), c(0x30, 7, clock);
  join(air, a, "lead", 10);
  join(air, b, "m1", 100);
  join(air, c, "m2", 100);
  run(clock, air, 1500);
  const std::vector<uint8_t> img = image(300 * fw_link::kChunk);
  FwEnd ea(a, clock, img, "0.39.0 Alpha"), eb(b, clock, img), ec(c, clock, img, "0.39.0 Alpha");
  // Halfway, the sending node goes out of reach: the member gives up and keeps its firmware
  TEST_ASSERT_EQUAL_STRING("", ea.offer(b.id()).c_str());
  runFw(clock, air, {&ea, &eb, &ec}, 600);
  TEST_ASSERT_TRUE(eb.rx.busy());
  // Another node offering meanwhile is told this one is busy
  TEST_ASSERT_EQUAL_STRING("", ec.offer(b.id(), "0.40.0 Alpha").c_str());
  runFw(clock, air, {&ea, &eb, &ec}, 100);
  TEST_ASSERT_TRUE(ec.tx.progress().state == fw_link::State::Failed);
  TEST_ASSERT_EQUAL_STRING("it is taking firmware from another node right now", ec.tx.progress().why.c_str());
  TEST_ASSERT_TRUE(eb.rx.busy() && eb.rx.progress().peer == a.id());
  air.away.insert(&a);
  runFw(clock, air, {&ea, &eb, &ec}, fw_link::kQuietMs + 100);
  TEST_ASSERT_TRUE(eb.rx.progress().state == fw_link::State::Failed);
  TEST_ASSERT_EQUAL(1, eb.sink.aborted);
  TEST_ASSERT_EQUAL(0, eb.sink.finished);
  TEST_ASSERT_TRUE(ea.tx.progress().state == fw_link::State::Failed);
  TEST_ASSERT_EQUAL(0, eb.rx.held());
  // Back, and sent again: this time it's cancelled at the sender
  air.away.clear();
  run(clock, air, 1500);
  TEST_ASSERT_EQUAL_STRING("", ea.offer(b.id()).c_str());
  runFw(clock, air, {&ea, &eb, &ec}, 300);
  TEST_ASSERT_TRUE(eb.rx.busy());
  ea.tx.cancel();
  TEST_ASSERT_TRUE(eb.rx.progress().state == fw_link::State::Failed);
  TEST_ASSERT_EQUAL_STRING("cancelled at the node sending it", eb.rx.progress().why.c_str());
  TEST_ASSERT_EQUAL(2, eb.sink.aborted);
  TEST_ASSERT_EQUAL(0, eb.sink.finished);
  // And again, to the end
  TEST_ASSERT_EQUAL_STRING("", ea.offer(b.id()).c_str());
  runUntilEnded(clock, air, {&ea, &eb, &ec}, ea, 30000);
  TEST_ASSERT_TRUE(eb.rx.installed());
  TEST_ASSERT_TRUE(eb.sink.data == img);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_net_wrap_unwrap);
  RUN_TEST(test_firmware_over_the_link);
  RUN_TEST(test_firmware_over_a_lossy_link);
  RUN_TEST(test_firmware_after_a_run_of_lost_chunks);
  RUN_TEST(test_firmware_with_a_bad_hash_is_not_installed);
  RUN_TEST(test_firmware_refused_by_the_member);
  RUN_TEST(test_firmware_to_a_member_on_older_firmware);
  RUN_TEST(test_firmware_sender_goes_quiet_or_cancels);
  RUN_TEST(test_net_parse_peers);
  RUN_TEST(test_net_dedupe);
  RUN_TEST(test_net_peers_expire);
  RUN_TEST(test_net_link_joins_two_members);
  RUN_TEST(test_leader_keeps_the_lead);
  RUN_TEST(test_one_leader_whatever_the_start_times);
  RUN_TEST(test_one_leader_at_long_uptimes);
  RUN_TEST(test_two_leaders_become_one);
  RUN_TEST(test_old_and_new_firmware_agree_on_the_leader);
  RUN_TEST(test_channel_finder);
  RUN_TEST(test_show_frames);
  RUN_TEST(test_output_effects);
  RUN_TEST(test_control_once);
  RUN_TEST(test_members_and_leader);
  RUN_TEST(test_change_reaches_everyone);
  RUN_TEST(test_late_joiner_asks);
  RUN_TEST(test_lossy_link);
  RUN_TEST(test_other_cluster_and_replays);
  RUN_TEST(test_recorded_frames_are_refused_after_a_restart);
  RUN_TEST(test_sidus_clash);
  RUN_TEST(test_frames_fit);
  RUN_TEST(test_health_in_hello);
  RUN_TEST(test_shared_config);
  RUN_TEST(test_cluster_ap_password);
  RUN_TEST(test_settle_before_acting);
  RUN_TEST(test_shared_sidus_address_moves);
  RUN_TEST(test_behind_until_the_newer_version_is_applied);
  RUN_TEST(test_refused_version_is_not_claimed_and_is_asked_for_again_later);
  RUN_TEST(test_version_too_big_for_memory_is_refused);
  RUN_TEST(test_room_to_apply);
  RUN_TEST(test_a_leader_that_restarts_does_not_get_the_lead_back);
  RUN_TEST(test_a_member_that_drops_out_does_not_take_the_lead);
  RUN_TEST(test_two_nodes_the_leader_stays_the_leader);
  RUN_TEST(test_a_password_is_only_removed_on_purpose);
  RUN_TEST(test_a_version_whose_maker_is_gone_reaches_the_leader);
  RUN_TEST(test_two_texts_under_one_version_number);
  RUN_TEST(test_a_version_that_stops_coming_is_given_up);
  RUN_TEST(test_channel_finder_after_a_rest);
  RUN_TEST(test_show_state_more_than_fits);
  RUN_TEST(test_fullest_hello_fits_its_frame);
  RUN_TEST(test_controls_in_order_with_their_results);
  RUN_TEST(test_a_restarted_member_s_commands_run);
  RUN_TEST(test_pairing_at_a_member);
  RUN_TEST(test_another_format_is_seen_and_the_newer_gives_way);
  RUN_TEST(test_one_sender_for_a_chosen_light);
  RUN_TEST(test_every_battery_light_arrives);
  RUN_TEST(test_a_wiped_counter_is_heard_again);
  RUN_TEST(test_timing_frames);
  RUN_TEST(test_member_table_full);
  RUN_TEST(test_same_counter_two_origins);
  RUN_TEST(test_blob_at_limit);
  RUN_TEST(test_type_is_authenticated);
  RUN_TEST(test_shared_json_is_stable);
  return UNITY_END();
}
