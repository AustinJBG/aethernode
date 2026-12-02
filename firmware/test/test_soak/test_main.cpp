// Soak (T-19): no other suite runs a clock past 24.8 days (2^31 ms, where a signed difference of two
// times turns round) or 49.7 days (2^32 ms, where millis() wraps to 0). These run the node's core,
// its playback and two cluster members on a 64-bit clock for a few seconds across each, and after
// 50 days with nothing happening, and check that a held look stays as it is with nothing extra sent,
// a fade and an effect carry on, a newer change still wins at an equal priority, and the cluster
// keeps its leader. Short windows only: the point is the clock's value, not the time spent.
#include <unity.h>

#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "aether/cluster.h"
#include "aether/config.h"
#include "aether/node_core.h"
#include "aether/playback.h"

using namespace aether;

void setUp() {}
void tearDown() {}

// Real time in 64 bits; millis() is its low 32 bits, as on the board
struct SoakClock : Clock {
  uint64_t t = 0;
  uint32_t millis() const override { return static_cast<uint32_t>(t); }
  uint32_t micros() const override { return static_cast<uint32_t>(t * 1000); }
};

constexpr uint64_t kWrap31 = 1ull << 31;  // 24.8 days
constexpr uint64_t kWrap32 = 1ull << 32;  // 49.7 days
constexpr uint64_t kDay = 86400000ull;

struct FakeDriver : OutputDriver {
  std::vector<std::pair<uint16_t, FixtureValues>> sets;
  bool begin() override { return true; }
  void setFixture(uint16_t id, const FixtureValues &v) override { sets.push_back({id, v}); }
  void tick() override {}
  DriverStatus status() const override { return DriverStatus(); }
  size_t sendsTo(uint16_t id) const {
    size_t n = 0;
    for (const auto &s : sets) n += s.first == id;
    return n;
  }
};

// An sACN data packet for universe 1 from the source whose CID starts with `cid`
static std::vector<uint8_t> e131(uint8_t cid, uint8_t priority, uint8_t seq, const std::vector<uint8_t> &slots) {
  const size_t n = 126 + slots.size();
  std::vector<uint8_t> p(n, 0);
  auto put16 = [&](size_t at, uint16_t v) { p[at] = v >> 8, p[at + 1] = v & 0xff; };
  auto put32 = [&](size_t at, uint32_t v) { put16(at, v >> 16), put16(at + 2, v & 0xffff); };
  put16(0, 0x0010);
  const char id[12] = {'A', 'S', 'C', '-', 'E', '1', '.', '1', '7', 0, 0, 0};
  memcpy(&p[4], id, 12);
  put16(16, static_cast<uint16_t>(0x7000 | (n - 16)));
  put32(18, 4);
  for (int i = 0; i < 16; i++) p[22 + i] = static_cast<uint8_t>(cid + i);
  put16(38, static_cast<uint16_t>(0x7000 | (n - 38)));
  put32(40, 2);
  strcpy(reinterpret_cast<char *>(&p[44]), "Console");
  p[108] = priority;
  p[111] = seq;
  put16(113, 1);
  put16(115, static_cast<uint16_t>(0x7000 | (n - 115)));
  p[117] = 0x02;
  p[118] = 0xa1;
  put16(121, 1);
  put16(123, static_cast<uint16_t>(slots.size() + 1));
  memcpy(&p[126], slots.data(), slots.size());
  return p;
}

// Lights 1 (channels 1-5) and 2 (6-10), at the speed they're set (no glide), no crossfade
struct Rig {
  SoakClock clock;
  FakeDriver drv;
  NodeCore node{drv, clock};
  Show show;
  Playback pb{clock, node.merger(), node.patch(), show};
  NodeConfig cfg;
  uint8_t seq[256] = {0};
  explicit Rig(uint64_t start) {
    clock.t = start;
    cfg.aputureSpeed = cfg.bulbSpeed = 0;
    addLight(cfg, 1);
    addLight(cfg, 2);
    node.applyConfig(cfg);
    node.merger().config().crossfadeMs = 0;
  }
  void step() {
    pb.tick();
    node.tick();
    clock.t += 10;
  }
  void run(uint32_t ms) {
    for (uint32_t i = 0; i < ms; i += 10) step();
  }
  const FixtureValues &out(uint8_t lightId) const { return node.output(static_cast<size_t>(node.patch().indexOfLight(lightId))); }
  void sacn(uint8_t cid, uint8_t priority, const std::vector<uint8_t> &slots) {
    const std::vector<uint8_t> p = e131(cid, priority, ++seq[cid], slots);
    const uint8_t ip[4] = {10, 0, 0, 5};
    node.onUdp(5568, p.data(), p.size(), ip, nullptr, 0);
  }
};

static FixtureValues fv(uint8_t dim, uint8_t r, uint8_t g, uint8_t b, uint8_t w = 0) {
  FixtureValues v;
  v.dim = dim, v.r = r, v.g = g, v.b = b, v.w = w;
  return v;
}

// A look held by local control: nothing changes and nothing more is sent, across each wrap and
// after 50 days in which the loop didn't run at all
static void test_a_held_look_stays_across_the_wraps() {
  for (uint64_t at : {kWrap31, kWrap32}) {
    Rig r(at - 1000);
    TEST_ASSERT_TRUE(r.pb.setLight(1, fv(180, 255, 0, 40)));
    r.run(500);
    const FixtureValues look = r.out(1);
    TEST_ASSERT_EQUAL(180, look.dim);
    TEST_ASSERT_EQUAL(40, look.b);
    TEST_ASSERT_EQUAL(1, r.drv.sets.size());  // light 1 once; light 2 has had no source
    r.run(2000);  // to 1.5 s past the wrap
    TEST_ASSERT_TRUE(r.out(1) == look);
    TEST_ASSERT_EQUAL(1, r.drv.sets.size());
    r.clock.t += 50 * kDay;
    r.run(2000);
    TEST_ASSERT_TRUE(r.out(1) == look);
    TEST_ASSERT_EQUAL(1, r.drv.sets.size());
    TEST_ASSERT_FALSE(r.pb.fading());
  }
}

// A 2 s fade started 1 s before the wrap: halfway at the wrap, never back toward its start, done on
// time, and not run again later (A-86: it replayed from black when millis() came round)
static void test_a_fade_runs_across_the_wraps() {
  for (uint64_t at : {kWrap31, kWrap32}) {
    Rig r(at - 1000);
    Scene s;
    s.id = 1;
    s.name = "S1";
    s.fadeMs = 2000;
    s.curve = FadeCurve::Linear;
    s.lights = {{1, fv(200, 255, 0, 0)}};
    r.show.scenes.push_back(s);
    TEST_ASSERT_TRUE(r.pb.goScene(1));
    uint8_t last = 0;
    for (int i = 0; i < 300; i++) {
      r.step();
      const uint8_t d = r.out(1).dim;
      TEST_ASSERT_TRUE_MESSAGE(d >= last, std::to_string(i).c_str());
      last = d;
      if (i == 100) {
        TEST_ASSERT_INT_WITHIN(15, 100, d);  // at the wrap itself
      }
    }
    TEST_ASSERT_EQUAL(200, last);
    TEST_ASSERT_FALSE(r.pb.fading());
    const size_t sends = r.drv.sets.size();
    r.run(2000);
    TEST_ASSERT_EQUAL(sends, r.drv.sets.size());
    r.clock.t += 50 * kDay;
    r.run(2000);
    TEST_ASSERT_EQUAL(200, r.out(1).dim);
    TEST_ASSERT_EQUAL(255, r.out(1).r);
    TEST_ASSERT_EQUAL(sends, r.drv.sets.size());
  }
}

// A strobe started 1.25 s before the wrap keeps its timing across it (lit for the first half of
// each second since it started), and each change is sent once. After 50 idle days it still runs,
// lit for exactly half of every cycle.
static void test_an_effect_keeps_running_across_the_wraps() {
  for (uint64_t at : {kWrap31, kWrap32}) {
    Rig r(at - 1250);
    TEST_ASSERT_TRUE(r.pb.setLight(1, fv(200, 0, 0, 0, 255)));
    EffectSpec sp;
    sp.type = EffectType::Strobe;
    sp.lights = {1};
    sp.periodMs = 1000;
    sp.size = 255;
    const uint64_t start = r.clock.t;
    TEST_ASSERT_NOT_EQUAL(0, r.node.startEffect(sp));
    size_t changes = 0;
    uint8_t prev = 0;
    for (int i = 0; i < 300; i++) {
      const uint64_t x = r.clock.t - start;
      r.step();
      const uint8_t d = r.out(1).dim;
      TEST_ASSERT_EQUAL_MESSAGE(x % 1000 < 500 ? 200 : 0, d, std::to_string(x).c_str());
      if (i == 0 || d != prev) changes++;
      prev = d;
    }
    TEST_ASSERT_EQUAL(changes, r.drv.sets.size());  // one send per change, no more
    r.clock.t += 50 * kDay;
    const size_t mid = r.drv.sets.size();
    size_t lit = 0;
    changes = 0;
    for (int i = 0; i < 200; i++) {  // two whole cycles
      r.step();
      const uint8_t d = r.out(1).dim;
      TEST_ASSERT_TRUE(d == 200 || d == 0);
      lit += d == 200;
      if (d != prev) changes++;
      prev = d;
    }
    TEST_ASSERT_EQUAL(100, lit);
    TEST_ASSERT_EQUAL(changes, r.drv.sets.size() - mid);
    TEST_ASSERT_EQUAL(200, r.node.merger().merged(static_cast<size_t>(r.node.patch().indexOfLight(1))).dim);  // the look under it is untouched
  }
}

// Two consoles at one priority: the one that changed the light last has it, across each wrap
static void test_a_newer_change_wins_across_the_wraps() {
  for (uint64_t at : {kWrap31, kWrap32}) {
    Rig r(at - 1000);
    std::vector<uint8_t> red(512, 0), blue(512, 0), green(512, 0);
    red[0] = 255, red[1] = 255;
    blue[0] = 255, blue[3] = 255;
    green[0] = 255, green[2] = 255;
    const std::vector<uint8_t> *fromA = &red;
    bool bSends = false;
    auto window = [&](int steps) {
      for (int i = 0; i < steps; i++) {
        if (i % 10 == 0) {  // each console every 100 ms
          r.sacn(0xA0, 100, *fromA);
          if (bSends) r.sacn(0xB0, 100, blue);
        }
        r.step();
      }
    };
    window(150);  // A: red, from 1 s before the wrap to 0.5 s after it
    TEST_ASSERT_EQUAL(255, r.out(1).r);
    TEST_ASSERT_EQUAL(0, r.out(1).b);
    bSends = true;
    window(50);  // B starts after the wrap with blue: the newer change
    TEST_ASSERT_EQUAL(255, r.out(1).b);
    TEST_ASSERT_EQUAL(0, r.out(1).r);
    fromA = &green;
    window(100);  // A changes to green: newer again
    TEST_ASSERT_EQUAL(255, r.out(1).g);
    TEST_ASSERT_EQUAL(0, r.out(1).b);
    TEST_ASSERT_EQUAL(3, r.drv.sendsTo(1));  // red, blue, green
  }
}

// A look set before 50 idle days (over the 2^32 wrap too) is still the older change: a console at
// the same priority as local control (50) that changes the light afterwards has it
static void test_a_newer_change_wins_after_50_idle_days() {
  Rig r(kWrap32 - 1000);
  TEST_ASSERT_TRUE(r.pb.setLight(1, fv(255, 0, 0, 0, 255)));
  r.run(1000);
  r.clock.t += 50 * kDay;
  r.run(1000);
  TEST_ASSERT_EQUAL(255, r.out(1).w);
  TEST_ASSERT_EQUAL(1, r.drv.sendsTo(1));
  std::vector<uint8_t> red(512, 0);
  red[0] = 255, red[1] = 255;
  for (int i = 0; i < 100; i++) {
    if (i % 10 == 0) r.sacn(0xA0, 50, red);
    r.step();
  }
  TEST_ASSERT_EQUAL(255, r.out(1).r);
  TEST_ASSERT_EQUAL(0, r.out(1).w);
  TEST_ASSERT_EQUAL(2, r.drv.sendsTo(1));
}

// ---- two cluster members ---------------------------------------------------------------------------

// Stand-in for AES-CCM (as in test_cluster): XOR with the key and the nonce, and a tag over both
struct SoakCrypto : cluster::Crypto {
  uint8_t tagOf(const uint8_t nonce[13], const uint8_t *plain, size_t n, int i) const {
    uint32_t h = 7 * 131u + i;
    for (int k = 0; k < 13; k++) h = h * 31 + nonce[k];
    for (size_t k = 0; k < n; k++) h = h * 31 + plain[k];
    return static_cast<uint8_t>(h >> 3);
  }
  bool seal(const uint8_t nonce[13], const uint8_t *in, size_t n, uint8_t *out) override {
    for (size_t i = 0; i < n; i++) out[i] = in[i] ^ 7 ^ nonce[i % 13];
    for (int i = 0; i < 8; i++) out[n + i] = tagOf(nonce, in, n, i);
    return true;
  }
  bool open(const uint8_t nonce[13], const uint8_t *in, size_t n, uint8_t *out) override {
    if (n < 8) return false;
    const size_t m = n - 8;
    for (size_t i = 0; i < m; i++) out[i] = in[i] ^ 7 ^ nonce[i % 13];
    for (int i = 0; i < 8; i++)
      if (in[m + i] != tagOf(nonce, out, m, i)) return false;
    return true;
  }
  uint32_t random32() override {
    static uint32_t n = 0;
    return 0x9E3779B9u * ++n;
  }
};

struct Pair;
struct PairRadio : cluster::Radio {
  Pair *pair = nullptr;
  int from = 0;
  bool send(const uint8_t *frame, size_t n) override;
};

// Two members that hear each other: a (the lower ID) and b
struct Pair {
  SoakClock clock;
  SoakCrypto crypto;
  PairRadio ra, rb;
  cluster::Core a{ra, crypto, clock}, b{rb, crypto, clock};
  uint8_t macA[6] = {0x24, 0x6f, 0x28, 0x00, 0x00, 0x10};
  uint8_t macB[6] = {0x24, 0x6f, 0x28, 0x00, 0x00, 0x20};
  explicit Pair(uint64_t start) {
    clock.t = start;
    ra.pair = rb.pair = this;
    ra.from = 0, rb.from = 1;
    a.setSelf(cluster::macId(macA), "a", 100, 1);
    b.setSelf(cluster::macId(macB), "b", 100, 2);
    a.setActive(true);
    b.setActive(true);
  }
  void run(uint32_t ms) {
    for (uint32_t t = 0; t < ms; t += 2) {
      clock.t += 2;
      a.tick();
      b.tick();
    }
  }
};

bool PairRadio::send(const uint8_t *frame, size_t n) {
  if (from == 0) pair->b.onFrame(pair->macA, frame, n, -50);
  else pair->a.onFrame(pair->macB, frame, n, -50);
  return true;
}

// The leader keeps the lead across each wrap, every frame is still taken, a change made just before
// the wrap reaches the other member after it, and a command sent at the wrap runs once
static void test_a_cluster_keeps_its_leader_across_the_wraps() {
  for (uint64_t at : {kWrap31, kWrap32}) {
    Pair p(at - 8000);
    p.run(6000);  // to 2 s before the wrap: they've met, and a has taken the lead
    TEST_ASSERT_TRUE(p.a.isLeader());
    TEST_ASSERT_FALSE(p.b.isLeader());
    TEST_ASSERT_TRUE(p.b.leader() == p.a.selfId());
    const uint32_t rejA = p.a.rejected(), rejB = p.b.rejected();
    int ran = 0;
    p.a.onControl = [&](uint64_t, const std::string &) { return ran++, 200; };
    for (int k = 0; k < 40; k++) {  // 4 s, from 2 s before the wrap
      if (k == 19) p.a.localChange(std::string(500, 'x'));  // 100 ms before it
      if (k == 20) {
        TEST_ASSERT_TRUE(p.b.sendControl("go") != 0);  // at it
      }
      p.run(100);
      TEST_ASSERT_EQUAL(1, p.a.members().size());
      TEST_ASSERT_EQUAL(1, p.b.members().size());
      TEST_ASSERT_TRUE(p.a.isLeader());
      TEST_ASSERT_FALSE(p.b.isLeader());
      TEST_ASSERT_TRUE(p.b.leader() == p.a.selfId());
    }
    TEST_ASSERT_EQUAL(rejA, p.a.rejected());
    TEST_ASSERT_EQUAL(rejB, p.b.rejected());
    TEST_ASSERT_EQUAL(1, ran);
    TEST_ASSERT_EQUAL(0, p.b.controlsWaiting());
    TEST_ASSERT_EQUAL(200, p.b.controlResults().back().code);
    cluster::Version v;
    std::string blob;
    TEST_ASSERT_TRUE(p.b.takeReceived(v, blob));
    TEST_ASSERT_TRUE(v == p.a.version());
    TEST_ASSERT_TRUE(blob == std::string(500, 'x'));
    p.b.setShared(v, blob);
    p.run(1500);
    TEST_ASSERT_TRUE(p.a.synced());
    TEST_ASSERT_TRUE(p.b.synced());
  }
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_a_held_look_stays_across_the_wraps);
  RUN_TEST(test_a_fade_runs_across_the_wraps);
  RUN_TEST(test_an_effect_keeps_running_across_the_wraps);
  RUN_TEST(test_a_newer_change_wins_across_the_wraps);
  RUN_TEST(test_a_newer_change_wins_after_50_idle_days);
  RUN_TEST(test_a_cluster_keeps_its_leader_across_the_wraps);
  return UNITY_END();
}
