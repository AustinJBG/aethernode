// OSC input: packet parsing (messages, bundles, malformed input) and address-to-action mapping.
#include <unity.h>

#include <cmath>

#include <cstring>
#include <string>
#include <vector>

#include "aether/osc.h"

using namespace aether;

void setUp() {}
void tearDown() {}

// Builds an OSC message: address, then args as (type, value)
struct Msg {
  std::vector<uint8_t> b;
  void str(const std::string &s) {
    for (char c : s) b.push_back(static_cast<uint8_t>(c));
    b.push_back(0);
    while (b.size() % 4) b.push_back(0);
  }
  void u32(uint32_t v) {
    for (int i = 3; i >= 0; i--) b.push_back(static_cast<uint8_t>(v >> (i * 8)));
  }
  Msg(const std::string &addr, const std::string &tags = "") {
    str(addr);
    str("," + tags);
  }
  Msg &i(int32_t v) { return u32(static_cast<uint32_t>(v)), *this; }
  Msg &f(float v) {
    uint32_t u;
    std::memcpy(&u, &v, 4);
    return u32(u), *this;
  }
  Msg &s(const std::string &v) { return str(v), *this; }
};

static bool one(const std::vector<uint8_t> &b, OscMsg &m) {
  std::vector<OscMsg> out;
  if (!parseOscPacket(b.data(), b.size(), out) || out.size() != 1) return false;
  m = out[0];
  return true;
}

static OscAction act(const Msg &msg) {
  OscMsg m;
  TEST_ASSERT_TRUE(one(msg.b, m));
  OscAction a;
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(oscToAction(m, a, err), err.c_str());
  return a;
}

static bool refused(const Msg &msg) {
  OscMsg m;
  if (!one(msg.b, m)) return true;
  OscAction a;
  std::string err;
  return !oscToAction(m, a, err);
}

void test_parse_message_args() {
  OscMsg m;
  TEST_ASSERT_TRUE(one(Msg("/light/1/dim", "fis").f(0.5f).i(3).s("hi").b, m));
  TEST_ASSERT_EQUAL_STRING("/light/1/dim", m.address.c_str());
  TEST_ASSERT_EQUAL(3, m.args.size());
  TEST_ASSERT_EQUAL('f', m.args[0].type);
  TEST_ASSERT_TRUE(m.args[0].f == 0.5f);
  TEST_ASSERT_EQUAL(3, m.args[1].i);
  TEST_ASSERT_EQUAL_STRING("hi", m.args[2].s.c_str());
}

void test_parse_bundle_and_rejects() {
  Msg a("/cue/go"), b("/master", "f");
  b.f(1);
  std::vector<uint8_t> bun;
  const char hdr[8] = {'#', 'b', 'u', 'n', 'd', 'l', 'e', 0};
  bun.insert(bun.end(), hdr, hdr + 8);
  bun.insert(bun.end(), 8, 0);  // time tag
  for (const Msg *m : {&a, &b}) {
    const uint32_t n = static_cast<uint32_t>(m->b.size());
    for (int i = 3; i >= 0; i--) bun.push_back(static_cast<uint8_t>(n >> (i * 8)));
    bun.insert(bun.end(), m->b.begin(), m->b.end());
  }
  std::vector<OscMsg> out;
  TEST_ASSERT_TRUE(parseOscPacket(bun.data(), bun.size(), out));
  TEST_ASSERT_EQUAL(2, out.size());
  TEST_ASSERT_EQUAL_STRING("/master", out[1].address.c_str());

  // Truncated, unpadded, not an address, unknown type
  Msg c("/master", "f");
  c.f(1);
  TEST_ASSERT_FALSE(parseOscPacket(c.b.data(), c.b.size() - 4, out));
  TEST_ASSERT_FALSE(parseOscPacket(c.b.data(), c.b.size() - 1, out));
  const uint8_t junk[8] = {'h', 'i', 0, 0, ',', 0, 0, 0};
  TEST_ASSERT_FALSE(parseOscPacket(junk, sizeof(junk), out));
  Msg d("/x", "b");
  d.i(0);
  TEST_ASSERT_FALSE(parseOscPacket(d.b.data(), d.b.size(), out));
}

void test_actions() {
  using K = OscAction::Kind;
  TEST_ASSERT_TRUE(act(Msg("/cue/go")).kind == K::CueGo);
  TEST_ASSERT_TRUE(act(Msg("/aether/cue/back")).kind == K::CueBack);
  OscAction a = act(Msg("/cue/3/go"));
  TEST_ASSERT_TRUE(a.kind == K::CueGoTo);
  TEST_ASSERT_EQUAL(3, a.n);
  a = act(Msg("/cue/go", "i").i(5));
  TEST_ASSERT_TRUE(a.kind == K::CueGoTo);
  TEST_ASSERT_EQUAL(5, a.n);
  a = act(Msg("/look/2/go", "f").f(1.5f));
  TEST_ASSERT_TRUE(a.kind == K::LookGo);
  TEST_ASSERT_EQUAL(2, a.n);
  TEST_ASSERT_EQUAL(1500, a.fadeMs);
  a = act(Msg("/master", "f").f(0.5f));
  TEST_ASSERT_TRUE(a.kind == K::Master);
  TEST_ASSERT_EQUAL(128, a.level);
  a = act(Msg("/master", "i").i(200));  // ints are 0-255
  TEST_ASSERT_EQUAL(200, a.level);
  a = act(Msg("/group/4/master", "f").f(1));
  TEST_ASSERT_TRUE(a.kind == K::GroupMaster);
  TEST_ASSERT_EQUAL(4, a.n);
  TEST_ASSERT_EQUAL(255, a.level);
  a = act(Msg("/blackout", "i").i(0));
  TEST_ASSERT_TRUE(a.kind == K::Blackout);
  TEST_ASSERT_EQUAL(0, a.level);
  TEST_ASSERT_EQUAL(1, act(Msg("/blackout")).level);
  TEST_ASSERT_TRUE(act(Msg("/release")).kind == K::Release);
  TEST_ASSERT_TRUE(act(Msg("/effect/stop")).kind == K::EffectStop);

  a = act(Msg("/light/1,g2/dim", "ff").f(0.75f).f(2));
  TEST_ASSERT_TRUE(a.kind == K::Light);
  TEST_ASSERT_EQUAL_STRING("1,g2", a.target.c_str());
  TEST_ASSERT_TRUE(a.has[0] && !a.has[1]);
  TEST_ASSERT_EQUAL(191, a.v[0]);
  TEST_ASSERT_EQUAL(2000, a.fadeMs);
  a = act(Msg("/light/all/rgb", "iii").i(255).i(0).i(64));
  TEST_ASSERT_TRUE(a.has[1] && a.has[2] && a.has[3] && !a.has[0]);
  TEST_ASSERT_EQUAL(64, a.v[3]);
  TEST_ASSERT_EQUAL(-1, a.fadeMs);
  a = act(Msg("/light/3/white", "f").f(1));
  TEST_ASSERT_TRUE(a.has[4]);

  a = act(Msg("/cue/go"));
  TEST_ASSERT_EQUAL(1, a.list);
  a = act(Msg("/list/2/go"));
  TEST_ASSERT_TRUE(a.kind == K::CueGo);
  TEST_ASSERT_EQUAL(2, a.list);
  a = act(Msg("/aether/list/3/cue/4/go"));
  TEST_ASSERT_TRUE(a.kind == K::CueGoTo);
  TEST_ASSERT_EQUAL(3, a.list);
  TEST_ASSERT_EQUAL(4, a.n);
  a = act(Msg("/list/8/back"));
  TEST_ASSERT_TRUE(a.kind == K::CueBack);
  TEST_ASSERT_EQUAL(8, a.list);
  TEST_ASSERT_TRUE(refused(Msg("/list/9/go")));
  TEST_ASSERT_TRUE(refused(Msg("/list/2/master", "f").f(1)));
  TEST_ASSERT_TRUE(refused(Msg("/list/2")));

  TEST_ASSERT_TRUE(refused(Msg("/nope")));
  TEST_ASSERT_TRUE(refused(Msg("/master")));
  TEST_ASSERT_TRUE(refused(Msg("/cue/x/go")));
  TEST_ASSERT_TRUE(refused(Msg("/light/1/hue", "f").f(1)));
  TEST_ASSERT_TRUE(refused(Msg("/light/1/rgb", "ff").f(1).f(1)));
  TEST_ASSERT_TRUE(refused(Msg("/look/1/go", "f").f(-1)));

  // A-131: numbers past what they can be, and NaN or infinite values
  TEST_ASSERT_TRUE(refused(Msg("/group/257/master", "f").f(0)));
  TEST_ASSERT_EQUAL(255, act(Msg("/group/255/master", "f").f(0)).n);
  TEST_ASSERT_TRUE(refused(Msg("/look/65537/go")));
  TEST_ASSERT_EQUAL(65535, act(Msg("/look/65535/go")).n);
  TEST_ASSERT_TRUE(refused(Msg("/master", "f").f(NAN)));
  TEST_ASSERT_TRUE(refused(Msg("/master", "f").f(INFINITY)));
  TEST_ASSERT_TRUE(refused(Msg("/look/1/go", "f").f(NAN)));
  TEST_ASSERT_TRUE(refused(Msg("/light/1/dim", "f").f(NAN)));
  TEST_ASSERT_TRUE(refused(Msg("/cue/go", "f").f(NAN)));
  TEST_ASSERT_TRUE(refused(Msg("/cue/go", "i").i(100000)));
  TEST_ASSERT_TRUE(refused(Msg("/master", "s").s("nan")));
}

// 0.30.0: Release from OSC: /look/<n>/release [fade], /cue/release and /list/<n>/release
void test_osc_release() {
  OscAction a;
  std::string err;
  OscMsg m;
  m.address = "/look/3/release";
  TEST_ASSERT_TRUE(oscToAction(m, a, err));
  TEST_ASSERT_TRUE(a.kind == OscAction::Kind::LookRelease);
  TEST_ASSERT_EQUAL(3, a.n);
  TEST_ASSERT_EQUAL(-1, a.fadeMs);
  m.address = "/cue/release";
  TEST_ASSERT_TRUE(oscToAction(m, a, err));
  TEST_ASSERT_TRUE(a.kind == OscAction::Kind::ListRelease);
  TEST_ASSERT_EQUAL(1, a.list);
  m.address = "/list/2/release";
  TEST_ASSERT_TRUE(oscToAction(m, a, err));
  TEST_ASSERT_TRUE(a.kind == OscAction::Kind::ListRelease);
  TEST_ASSERT_EQUAL(2, a.list);
  m.address = "/scene/70000/release";
  TEST_ASSERT_FALSE(oscToAction(m, a, err));
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_osc_release);
  RUN_TEST(test_parse_message_args);
  RUN_TEST(test_parse_bundle_and_rejects);
  RUN_TEST(test_actions);
  return UNITY_END();
}
