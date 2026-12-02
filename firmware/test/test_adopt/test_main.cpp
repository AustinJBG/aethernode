// Adopting a new node over ESP-NOW: it finds the others' channel, they list it, and adopting sends
// it the network and cluster sealed so that only it can read them, once, even over a lossy link.
#include <unity.h>

#include <algorithm>
#include <cstring>
#include <functional>
#include <set>
#include <string>
#include <vector>

#include "aether/adopt.h"

using namespace aether;
using namespace aether::adopt;

void setUp() {}
void tearDown() {}

struct FakeClock : Clock {
  uint32_t t = 1000;
  uint32_t millis() const override { return t; }
  uint32_t micros() const override { return t * 1000; }
};

// Stand-ins. "Curve25519": pub = priv ^ 0x5A, shared = a ^ b (the same from both ends, and
// different for another key). Hash: FNV spread over 32 bytes. Seal: XOR with key and nonce, tag
// over all three.
struct FakeCrypto : Crypto {
  uint8_t seed = 1;
  void random(uint8_t *o, size_t n) override {
    for (size_t i = 0; i < n; i++) o[i] = seed = static_cast<uint8_t>(seed * 73 + 41);
  }
  bool keyPair(uint8_t priv[32], uint8_t pub[32]) override {
    random(priv, 32);
    for (int i = 0; i < 32; i++) pub[i] = priv[i] ^ 0x5A;
    return true;
  }
  bool shared(const uint8_t priv[32], const uint8_t peer[32], uint8_t out[32]) override {
    for (int i = 0; i < 32; i++) out[i] = priv[i] ^ peer[i] ^ 0x5A;
    return true;
  }
  void sha256(const uint8_t *in, size_t n, uint8_t out[32]) override {
    uint32_t h = 2166136261u;
    for (int k = 0; k < 32; k++) {
      for (size_t i = 0; i < n; i++) h = (h ^ in[i]) * 16777619u;
      h = (h ^ static_cast<uint32_t>(k)) * 16777619u;
      out[k] = static_cast<uint8_t>(h >> 11);
    }
  }
  uint8_t tag(const uint8_t key[16], const uint8_t nonce[kNonce], const uint8_t *plain, size_t n, int i) {
    uint32_t h = 7u + static_cast<uint32_t>(i);
    for (int k = 0; k < 16; k++) h = h * 31 + key[k];
    for (size_t k = 0; k < kNonce; k++) h = h * 31 + nonce[k];
    for (size_t k = 0; k < n; k++) h = h * 31 + plain[k];
    return static_cast<uint8_t>(h >> 5);
  }
  bool seal(const uint8_t key[16], const uint8_t nonce[kNonce], const uint8_t *in, size_t n, uint8_t *out) override {
    for (size_t i = 0; i < n; i++) out[i] = in[i] ^ key[i % 16] ^ nonce[i % kNonce];
    for (size_t i = 0; i < kTag; i++) out[n + i] = tag(key, nonce, in, n, static_cast<int>(i));
    return true;
  }
  bool open(const uint8_t key[16], const uint8_t nonce[kNonce], const uint8_t *in, size_t n, uint8_t *out) override {
    if (n < kTag) return false;
    const size_t m = n - kTag;
    for (size_t i = 0; i < m; i++) out[i] = in[i] ^ key[i % 16] ^ nonce[i % kNonce];
    for (size_t i = 0; i < kTag; i++)
      if (in[m + i] != tag(key, nonce, out, m, static_cast<int>(i))) return false;
    return true;
  }
};

// Broadcast within a channel. Frames sent are delivered by pump(), so a test can drop some.
struct Air;
struct Port : Radio {
  Air *air = nullptr;
  uint8_t channel = 1;
  int index = 0;
  bool send(const uint8_t *f, size_t n) override;
};
struct Air {
  struct Sent {
    int from;
    uint8_t channel;
    std::vector<uint8_t> f;
  };
  std::vector<Sent> q;
  std::vector<Port *> ports;
  std::vector<std::function<void(const uint8_t *, size_t)>> rx;
  int dropType = 0;  // drop frames of this type (once each) when set
  int dropsLeft = 0;
  void add(Port &p, std::function<void(const uint8_t *, size_t)> f) {
    p.air = this;
    p.index = static_cast<int>(ports.size());
    ports.push_back(&p);
    rx.push_back(f);
  }
  void pump() {
    std::vector<Sent> now;
    now.swap(q);
    for (const Sent &s : now) {
      if (dropsLeft && s.f[3] == dropType) {
        dropsLeft--;
        continue;
      }
      for (size_t i = 0; i < ports.size(); i++)
        if (static_cast<int>(i) != s.from && ports[i]->channel == s.channel) rx[i](s.f.data(), s.f.size());
    }
  }
};
bool Port::send(const uint8_t *f, size_t n) {
  air->q.push_back({index, channel, std::vector<uint8_t>(f, f + n)});
  return true;
}

struct Rig {
  FakeClock clock;
  FakeCrypto cryptoNew, cryptoOld;
  Air air;
  Port pNew, pOld;
  NewNode fresh{pNew, cryptoNew, clock};
  Scout scout{pOld, cryptoOld, clock};
  std::vector<Creds> got;
  Rig(uint8_t oldChannel = 6) {
    cryptoOld.seed = 99;
    pOld.channel = oldChannel;
    air.add(pNew, [this](const uint8_t *f, size_t n) { fresh.onFrame(f, n, -50); });
    air.add(pOld, [this](const uint8_t *f, size_t n) { scout.onFrame(f, n, -61); });
    fresh.setChannel = [this](uint8_t ch) { pNew.channel = ch; };
    fresh.onAdopted = [this](const Creds &c, uint64_t) {
      got.push_back(c);
      return true;
    };
    TEST_ASSERT_TRUE(fresh.begin(0x1c8f572e6e7cULL, "aethernode-6e7c", "esp32dev", "0.18.0 InDev"));
    scout.setSelf(0x20500d4eaa34ULL, "aethernode-aa34", "main", oldChannel);
    fresh.setOn(true);
    scout.setOn(true);
  }
  void run(uint32_t ms, uint32_t step = 50) {
    for (uint32_t t = 0; t < ms; t += step) {
      clock.t += step;
      fresh.tick();
      scout.tick();
      air.pump();
    }
  }
};

Creds sample() {
  Creds c;
  c.ssid = "SAMGN";
  c.pass = "correct horse battery";
  c.cluster = "main";
  for (int i = 0; i < 16; i++) c.key[i] = static_cast<uint8_t>(0xA0 + i);
  c.channel = 6;
  return c;
}

static void test_finds_the_channel() {
  Rig r(11);
  r.run(13 * kDwellMs + 2000);
  TEST_ASSERT_TRUE(r.fresh.anchored());
  TEST_ASSERT_EQUAL(11, r.fresh.channel());
  TEST_ASSERT_EQUAL_STRING("aethernode-aa34", r.fresh.heardName().c_str());
  // and stays: no more hopping while the Here keeps coming
  r.run(5000);
  TEST_ASSERT_EQUAL(11, r.pNew.channel);
  TEST_ASSERT_EQUAL(1u, r.scout.nearby().size());
  const Found &f = r.scout.nearby()[0];
  TEST_ASSERT_EQUAL_STRING("aethernode-6e7c", f.name.c_str());
  TEST_ASSERT_EQUAL_STRING("esp32dev", f.board.c_str());
  TEST_ASSERT_EQUAL_STRING("0.18.0 InDev", f.fw.c_str());
  TEST_ASSERT_EQUAL(-61, f.rssi);
  // the same check code at both ends
  TEST_ASSERT_EQUAL(6u, r.fresh.code().size());
  TEST_ASSERT_EQUAL_STRING(r.fresh.code().c_str(), f.code.c_str());
}

static void test_hops_again_when_they_go_quiet() {
  Rig r(3);
  r.run(13 * kDwellMs + 2000);
  TEST_ASSERT_TRUE(r.fresh.anchored());
  r.scout.setOn(false);
  r.run(kAnchorMs + 1000);
  TEST_ASSERT_FALSE(r.fresh.anchored());
}

static void test_no_hopping_while_not_allowed() {
  Rig r(9);
  r.fresh.setHopAllowed(false);
  r.run(10000);
  TEST_ASSERT_FALSE(r.fresh.anchored());
  TEST_ASSERT_EQUAL(1, r.pNew.channel);  // where it was: someone is on its access point
  TEST_ASSERT_EQUAL(0u, r.scout.nearby().size());
}

static void test_adopt() {
  Rig r(6);
  r.run(13 * kDwellMs + 2000);
  TEST_ASSERT_TRUE(r.scout.adopt(0x1c8f572e6e7cULL, sample()));
  r.run(1000);
  TEST_ASSERT_EQUAL(1u, r.got.size());
  const Creds &c = r.got[0];
  TEST_ASSERT_EQUAL_STRING("SAMGN", c.ssid.c_str());
  TEST_ASSERT_EQUAL_STRING("correct horse battery", c.pass.c_str());
  TEST_ASSERT_EQUAL_STRING("main", c.cluster.c_str());
  TEST_ASSERT_EQUAL_HEX8_ARRAY(sample().key, c.key, 16);
  TEST_ASSERT_EQUAL(6, c.channel);
  TEST_ASSERT_TRUE(r.scout.job().state == Scout::State::Done);
  TEST_ASSERT_TRUE(r.fresh.adopted());
  TEST_ASSERT_EQUAL(0u, r.scout.nearby().size());  // no longer new
}

// The password never goes out as it is
static void test_sealed() {
  Rig r(6);
  r.run(13 * kDwellMs + 2000);
  std::vector<std::vector<uint8_t>> seen;
  r.air.rx[0] = [&](const uint8_t *f, size_t n) {
    seen.emplace_back(f, f + n);
    r.fresh.onFrame(f, n, -50);
  };
  TEST_ASSERT_TRUE(r.scout.adopt(0x1c8f572e6e7cULL, sample()));
  r.run(500);
  TEST_ASSERT_TRUE(seen.size() > 0);
  const std::string pass = "correct horse";
  for (const auto &f : seen) TEST_ASSERT_TRUE(std::search(f.begin(), f.end(), pass.begin(), pass.end()) == f.end());
}

// The answer is lost a few times: the Adopt comes again, it's applied once and answered again
static void test_lost_answer() {
  Rig r(6);
  r.run(13 * kDwellMs + 2000);
  r.air.dropType = static_cast<int>(Type::Adopted);
  r.air.dropsLeft = 3;
  TEST_ASSERT_TRUE(r.scout.adopt(0x1c8f572e6e7cULL, sample()));
  r.run(3000);
  TEST_ASSERT_EQUAL(1u, r.got.size());
  TEST_ASSERT_TRUE(r.scout.job().state == Scout::State::Done);
}

// An Adopt sealed for another key (someone else's) can't be opened, and one for another node is
// ignored. Once adopted, a second, different Adopt isn't taken.
static void test_wrong_key_and_others() {
  Rig r(6);
  r.run(13 * kDwellMs + 2000);
  // for another node
  uint8_t f[kMaxFrame];
  memset(f, 0, sizeof(f));
  f[0] = kMagic0, f[1] = kMagic1, f[2] = kFormat, f[3] = static_cast<uint8_t>(Type::Adopt);
  r.fresh.onFrame(f, kHead + 12 + kPub + kNonce + 40, -50);
  TEST_ASSERT_EQUAL(0u, r.got.size());
  // to us, sealed with junk
  const uint8_t id[6] = {0x1c, 0x8f, 0x57, 0x2e, 0x6e, 0x7c};
  memcpy(f + kHead, id, 6);
  for (size_t i = kHead + 12; i < kHead + 12 + kPub + kNonce + 40; i++) f[i] = static_cast<uint8_t>(i * 7);
  r.fresh.onFrame(f, kHead + 12 + kPub + kNonce + 40, -50);
  TEST_ASSERT_EQUAL(0u, r.got.size());
  TEST_ASSERT_FALSE(r.fresh.adopted());
  // a real one; after it, the same node takes no other
  TEST_ASSERT_TRUE(r.scout.adopt(0x1c8f572e6e7cULL, sample()));
  r.run(600);
  TEST_ASSERT_EQUAL(1u, r.got.size());
  r.fresh.onFrame(f, kHead + 12 + kPub + kNonce + 40, -50);
  TEST_ASSERT_EQUAL(1u, r.got.size());
}

// A-124: the one Adopted answer is lost. The node already holds the settings it was sent, so it no
// longer counts as new; it still answers the adopting node's next Adopt (it used to stop
// listening, and the page said "no answer" for a node that had joined)
static void test_answers_again_after_taking_the_settings() {
  Rig r(6);
  r.run(13 * kDwellMs + 2000);
  r.air.dropType = static_cast<int>(Type::Adopted);
  r.air.dropsLeft = 1;
  TEST_ASSERT_TRUE(r.scout.adopt(0x1c8f572e6e7cULL, sample()));
  for (int i = 0; i < 100 && r.got.empty(); i++) r.run(50);
  TEST_ASSERT_EQUAL(1u, r.got.size());
  r.fresh.setOn(false);  // (what the app does once its settings say it isn't new)
  TEST_ASSERT_TRUE(r.fresh.on());
  r.run(3000);
  TEST_ASSERT_EQUAL(1u, r.got.size());  // taken once
  TEST_ASSERT_TRUE(r.scout.job().state == Scout::State::Done);
}

// A-67: with its access point's channel set, hopping stays on it three visits in four, and still
// looks at every other channel
static void test_hopping_stays_mostly_home() {
  FakeClock clock;
  FakeCrypto crypto;
  Port p;
  Air air;
  air.add(p, [](const uint8_t *, size_t) {});
  NewNode n(p, crypto, clock);
  TEST_ASSERT_TRUE(n.begin(0x1c8f572e6e7cULL, "aethernode-6e7c", "esp32dev", "0.23.0 InDev"));
  n.setChannel = [&](uint8_t ch) { p.channel = ch; };
  n.setHome(6);
  n.setOn(true);
  std::set<uint8_t> seen;
  uint32_t home = 0, all = 0;
  for (uint32_t t = 0; t < 60000; t += 50) {
    clock.t += 50;
    n.tick();
    air.pump();
    all++;
    if (p.channel == 6) home++;
    seen.insert(p.channel);
  }
  TEST_ASSERT_TRUE(home * 100 >= all * 72);
  TEST_ASSERT_TRUE(home * 100 <= all * 80);
  TEST_ASSERT_EQUAL(13, seen.size());
}

static void test_no_answer() {
  Rig r(6);
  r.run(13 * kDwellMs + 2000);
  r.fresh.setOn(false);  // gone (restarted, out of range)
  TEST_ASSERT_TRUE(r.scout.adopt(0x1c8f572e6e7cULL, sample()));
  r.run(kAdoptTries * kAdoptRetryMs + 1000);
  TEST_ASSERT_TRUE(r.scout.job().state == Scout::State::NoAnswer);
  TEST_ASSERT_FALSE(r.scout.adopt(0x123456789abcULL, sample()));  // not heard
}

static void test_creds_limits() {
  uint8_t b[kMaxFrame];
  size_t n = 0;
  Creds c = sample();
  TEST_ASSERT_TRUE(packCreds(c, b, sizeof(b), n));
  Creds back;
  TEST_ASSERT_TRUE(unpackCreds(b, n, back));
  TEST_ASSERT_EQUAL_STRING(c.pass.c_str(), back.pass.c_str());
  // the longest there can be still fits in one frame
  c.ssid.assign(32, 's'), c.pass.assign(63, 'p'), c.cluster.assign(32, 'c');
  TEST_ASSERT_TRUE(packCreds(c, b, sizeof(b), n));
  TEST_ASSERT_TRUE(kHead + 12 + kPub + kNonce + n + kTag <= kMaxFrame);
  c.pass.assign(64, 'p');
  TEST_ASSERT_FALSE(packCreds(c, b, sizeof(b), n));
  TEST_ASSERT_FALSE(unpackCreds(b, 5, back));
  // Wi-Fi left out: a cluster over ESP-NOW only
  Creds k;
  k.cluster = "show";
  TEST_ASSERT_TRUE(packCreds(k, b, sizeof(b), n));
  TEST_ASSERT_TRUE(unpackCreds(b, n, back));
  TEST_ASSERT_TRUE(back.ssid.empty());
}

// A Here frame from a node claiming to be on `channel`, captured from a scout
static std::vector<uint8_t> hereNaming(uint8_t channel) {
  FakeClock clock;
  FakeCrypto crypto;
  Air air;
  Port p;
  air.add(p, [](const uint8_t *, size_t) {});
  Scout s{p, crypto, clock};
  s.setSelf(0x20500d4eaa99ULL, "aethernode-aa99", "x", channel);
  s.setOn(true);
  s.tick();
  for (const auto &f : air.q)
    if (f.f[3] == static_cast<uint8_t>(Type::Here)) return f.f;
  TEST_FAIL_MESSAGE("no Here");
  return {};
}

// A-48: a Here is unsigned. One naming another channel than the one it came on used to move the
// radio at once, taking the setup access point (and the phone on it) away.
static void test_a_here_naming_another_channel() {
  const std::vector<uint8_t> here = hereNaming(11);
  {
    Rig r(6);
    r.fresh.setHopAllowed(false);  // someone is on its access point
    for (int i = 0; i < 3; i++) r.fresh.onFrame(here.data(), here.size(), -40);
    TEST_ASSERT_EQUAL(1, r.pNew.channel);
    TEST_ASSERT_FALSE(r.fresh.anchored());
  }
  {
    Rig r(6);  // hopping allowed: one Here isn't enough, a second soon after is
    r.fresh.onFrame(here.data(), here.size(), -40);
    TEST_ASSERT_EQUAL(1, r.pNew.channel);
    TEST_ASSERT_FALSE(r.fresh.anchored());
    r.clock.t += 1000;
    r.fresh.onFrame(here.data(), here.size(), -40);
    TEST_ASSERT_EQUAL(11, r.pNew.channel);
    TEST_ASSERT_TRUE(r.fresh.anchored());
  }
}

// A beacon as a new node sends it, with this ID, key and name
static std::vector<uint8_t> beacon(uint64_t id, uint8_t keyByte, const char *name) {
  FakeClock clock;
  FakeCrypto crypto;
  crypto.seed = keyByte;
  Air air;
  Port p;
  air.add(p, [](const uint8_t *, size_t) {});
  NewNode n{p, crypto, clock};
  TEST_ASSERT_TRUE(n.begin(id, name, "esp32dev", "0.22.2 InDev"));
  n.setOn(true);
  n.tick();
  for (const auto &s : air.q)
    if (s.f[3] == static_cast<uint8_t>(Type::Beacon)) return s.f;
  TEST_FAIL_MESSAGE("no beacon");
  return {};
}

// A-44: a second key for a new node's ID used to replace the first, so whoever sent it got the
// credentials. The first key is kept and the node can't be adopted while the other is heard; nor
// can two nodes showing one name.
static void test_a_second_key_for_one_id() {
  Rig r(6);
  r.run(13 * kDwellMs + 2000);
  TEST_ASSERT_EQUAL(1u, r.scout.nearby().size());
  const Found first = r.scout.nearby()[0];
  TEST_ASSERT_FALSE(r.scout.clashed(first.id));
  const std::vector<uint8_t> forged = beacon(first.id, 200, "aethernode-6e7c");
  r.scout.onFrame(forged.data(), forged.size(), -40);
  TEST_ASSERT_EQUAL(1u, r.scout.nearby().size());
  TEST_ASSERT_EQUAL_MEMORY(first.pub, r.scout.nearby()[0].pub, kPub);  // the first key kept
  TEST_ASSERT_EQUAL_STRING(first.code.c_str(), r.scout.nearby()[0].code.c_str());
  TEST_ASSERT_TRUE(r.scout.clashed(first.id));
  TEST_ASSERT_FALSE(r.scout.adopt(first.id, sample()));
  TEST_ASSERT_EQUAL(0u, r.got.size());
  // the other one stops: after kForgetMs the node can be adopted
  r.run(kForgetMs + 1000);
  TEST_ASSERT_FALSE(r.scout.clashed(first.id));
  TEST_ASSERT_TRUE(r.scout.adopt(first.id, sample()));
  r.run(2000);
  TEST_ASSERT_EQUAL(1u, r.got.size());

  // another ID with the same name: both marked
  Rig s(6);
  s.run(13 * kDwellMs + 2000);
  const uint64_t real = s.scout.nearby()[0].id;
  const std::vector<uint8_t> twin = beacon(0x1c8f572e9999ULL, 201, "aethernode-6e7c");
  s.scout.onFrame(twin.data(), twin.size(), -40);
  TEST_ASSERT_EQUAL(2u, s.scout.nearby().size());
  TEST_ASSERT_TRUE(s.scout.clashed(real));
  TEST_ASSERT_TRUE(s.scout.clashed(0x1c8f572e9999ULL));
  TEST_ASSERT_FALSE(s.scout.adopt(0x1c8f572e9999ULL, sample()));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_finds_the_channel);
  RUN_TEST(test_hops_again_when_they_go_quiet);
  RUN_TEST(test_no_hopping_while_not_allowed);
  RUN_TEST(test_adopt);
  RUN_TEST(test_sealed);
  RUN_TEST(test_lost_answer);
  RUN_TEST(test_wrong_key_and_others);
  RUN_TEST(test_no_answer);
  RUN_TEST(test_creds_limits);
  RUN_TEST(test_a_here_naming_another_channel);
  RUN_TEST(test_a_second_key_for_one_id);
  RUN_TEST(test_answers_again_after_taking_the_settings);
  RUN_TEST(test_hopping_stays_mostly_home);
  return UNITY_END();
}
