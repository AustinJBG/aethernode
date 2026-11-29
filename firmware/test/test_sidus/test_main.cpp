// Aputure (Sidus Mesh) lights: the command payloads against the published vectors, how light
// values become commands, the driver's scheduling, and sharing the radio with BR Mesh.
#include <unity.h>

#include "../fakes.h"
#include "aether/brmesh_driver.h"
#include "aether/config.h"
#include "aether/sidus.h"

using namespace aether;

void setUp() {}
void tearDown() {}

static void expectPayload(const char *hex, const uint8_t *p) {
  uint8_t w[10];
  for (int i = 0; i < 10; i++) sscanf(hex + 2 * i, "%2hhx", &w[i]);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(w, p, 10);
}

// Vectors from ESP-LIGHTING-DESK docs/PROTOCOL.md, all three confirmed on an MC Pro
static void test_payload_vectors() {
  uint8_t p[10];
  sidus::intensity(p, 100);
  expectPayload("a800000000000000198f", p);
  sidus::cct(p, 3200, 220);
  expectPayload("0e000000004001143782", p);
  sidus::power(p, true);
  expectPayload("8d00000000000000018c", p);
  sidus::power(p, false);
  expectPayload("8c00000000000000008c", p);
}

static void test_checksum_and_fields() {
  uint8_t p[10];
  sidus::hsi(p, 0, 100, 300);  // red at 30%, as sent to the MC Pro
  expectPayload("e5000000000019004b81", p);
  sidus::cct(p, 12000, 1000);  // above 10000 K sets bit 42
  TEST_ASSERT_TRUE(p[5] & 0x04);
  uint8_t sum = 0;
  for (int i = 1; i < 10; i++) sum = static_cast<uint8_t>(sum + p[i]);
  TEST_ASSERT_EQUAL_HEX8(sum, p[0]);
}

static FixtureValues fv(uint8_t dim, uint8_t r, uint8_t g, uint8_t b, uint8_t w) {
  FixtureValues v;
  v.dim = dim, v.r = r, v.g = g, v.b = b, v.w = w;
  return v;
}

static void test_render_off_and_white() {
  uint8_t p[10], want[10];
  TEST_ASSERT_FALSE(sidus::render(fv(0, 255, 0, 0, 0), 5600, false, p));
  // a dimmer with no colour and no white is dark, like any RGBW light (it was full white)
  TEST_ASSERT_FALSE(sidus::render(fv(255, 0, 0, 0, 0), 3200, false, p));
  // W is the white's level: down to 1, and 0 is off (no jump to full)
  TEST_ASSERT_TRUE(sidus::render(fv(255, 0, 0, 0, 255), 3200, false, p));
  sidus::cct(want, 3200, 1000);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, p, 10);
  TEST_ASSERT_TRUE(sidus::render(fv(255, 0, 0, 0, 1), 3200, false, p));
  sidus::cct(want, 3200, 4);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, p, 10);
  TEST_ASSERT_FALSE(sidus::render(fv(255, 0, 0, 0, 0), 3200, false, p));
  // and it scales with intensity
  TEST_ASSERT_TRUE(sidus::render(fv(128, 0, 0, 0, 255), 3200, false, p));
  sidus::cct(want, 3200, 502);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, p, 10);
  // W at half with the dimmer at full: CCT at 50%
  TEST_ASSERT_TRUE(sidus::render(fv(255, 0, 0, 0, 128), 5600, false, p));
  sidus::cct(want, 5600, 502);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, p, 10);
  // equal R, G and B is white too (CCT), unless RGB only
  TEST_ASSERT_TRUE(sidus::render(fv(255, 100, 100, 100, 0), 5600, false, p));
  TEST_ASSERT_EQUAL_HEX8(0x82, p[9]);
  TEST_ASSERT_TRUE(sidus::render(fv(255, 100, 100, 100, 0), 5600, true, p));
  TEST_ASSERT_EQUAL_HEX8(0x81, p[9]);
}

// The values' colour temperature and tint override the light's own kelvin
static void test_render_ct_gm() {
  uint8_t p[10], want[10];
  FixtureValues v = fv(255, 0, 0, 0, 255);
  v.ct = kelvinCt(3200);
  TEST_ASSERT_TRUE(sidus::render(v, 5600, false, p));
  sidus::cct(want, ctKelvin(v.ct), 1000);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, p, 10);
  TEST_ASSERT_TRUE(ctKelvin(v.ct) >= 3170 && ctKelvin(v.ct) <= 3230);
  v.gm = tintGm(-4);
  TEST_ASSERT_TRUE(sidus::render(v, 5600, false, p));
  sidus::cct(want, ctKelvin(v.ct), 1000, -4);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, p, 10);
  // the ends and the conversions
  TEST_ASSERT_EQUAL(0, ctKelvin(0));
  TEST_ASSERT_EQUAL(2000, ctKelvin(1));
  TEST_ASSERT_EQUAL(10000, ctKelvin(255));
  TEST_ASSERT_EQUAL(1, kelvinCt(1500));
  TEST_ASSERT_EQUAL(255, kelvinCt(20000));
  TEST_ASSERT_EQUAL(0, kelvinCt(0));
  for (int t = -10; t <= 10; t++) TEST_ASSERT_EQUAL(t, gmTint(tintGm(t)));
  TEST_ASSERT_EQUAL(128, tintGm(0));
  TEST_ASSERT_EQUAL(0, gmTint(0));
  for (unsigned k = 2000; k <= 10000; k += 50) TEST_ASSERT_TRUE(ctKelvin(kelvinCt(k)) + 20u >= k && ctKelvin(kelvinCt(k)) <= k + 20u);
}

static void test_render_colour() {
  uint8_t p[10], want[10];
  TEST_ASSERT_TRUE(sidus::render(fv(255, 255, 0, 0, 0), 5600, false, p));
  sidus::hsi(want, 0, 100, 1000);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, p, 10);
  TEST_ASSERT_TRUE(sidus::render(fv(255, 0, 0, 255, 0), 5600, false, p));
  sidus::hsi(want, 240, 100, 1000);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, p, 10);
  // half intensity halves it; W pales the colour
  TEST_ASSERT_TRUE(sidus::render(fv(128, 0, 255, 0, 0), 5600, false, p));
  sidus::hsi(want, 120, 100, 502);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, p, 10);
  TEST_ASSERT_TRUE(sidus::render(fv(255, 200, 0, 0, 55), 5600, false, p));
  sidus::hsi(want, 0, 78, 1000);  // (255, 55, 55)
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, p, 10);
  // the faintest light still gets 0.1%
  TEST_ASSERT_TRUE(sidus::render(fv(1, 1, 0, 0, 0), 5600, false, p));
  sidus::hsi(want, 0, 100, 1);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, p, 10);
}

// Records what it was asked to send: dst, then the payload
struct FakeEncoder : SidusEncoder {
  std::vector<std::pair<uint16_t, std::vector<uint8_t>>> sent;
  bool fail = false;
  size_t encode(uint16_t dst, const uint8_t payload[sidus::kPayload], uint8_t adv[31]) override {
    if (fail) return 0;
    sent.push_back({dst, std::vector<uint8_t>(payload, payload + sidus::kPayload)});
    adv[0] = 2, adv[1] = 0x2A, adv[2] = static_cast<uint8_t>(sent.size());
    return 3;
  }
  uint8_t type(size_t i) const { return sent[i].second[9]; }
  uint8_t byte8(size_t i) const { return sent[i].second[8]; }
};

struct Rig {
  FakeClock clock;
  FakeAdvertiser adv;
  FakeEncoder enc;
  SidusDriver drv{adv, clock, enc};
  Rig() {
    adv.clock = &clock;
    drv.tunables().airMs = 60;
    drv.tunables().copies = 2;
    drv.tunables().refreshMs = 0;
    drv.configure({SidusLight{10, 0x0100, 5600, false}, SidusLight{11, 0x0101, 3200, false}});
  }
  // Runs the driver alone, as the router would with no bulbs
  void run(uint32_t ms) {
    for (uint32_t i = 0; i < ms; i++) {
      drv.tick();
      if (!drv.onAir()) drv.startNext();
      clock.ms++;
    }
  }
};

static void test_driver_powers_on_then_sends_state_twice() {
  Rig r;
  TEST_ASSERT_TRUE(r.drv.handles(10));
  TEST_ASSERT_FALSE(r.drv.handles(1));
  r.drv.setFixture(10, fv(255, 0, 0, 0, 255));
  r.run(1000);
  TEST_ASSERT_EQUAL(4, r.enc.sent.size());
  TEST_ASSERT_EQUAL_HEX16(0x0100, r.enc.sent[0].first);
  TEST_ASSERT_EQUAL_HEX8(0x8C, r.enc.type(0));  // on, twice
  TEST_ASSERT_EQUAL(1, r.enc.byte8(0));
  TEST_ASSERT_EQUAL_HEX8(0x8C, r.enc.type(1));
  TEST_ASSERT_EQUAL_HEX8(0x82, r.enc.type(2));  // the state, twice
  TEST_ASSERT_EQUAL_HEX8(0x82, r.enc.type(3));
  // each message is on air for its time, then stopped
  TEST_ASSERT_EQUAL(60, r.adv.started[1].at - r.adv.started[0].at);
  TEST_ASSERT_FALSE(r.adv.on);
}

static void test_driver_newest_wins_and_unchanged_is_skipped() {
  Rig r;
  r.drv.setFixture(10, fv(255, 0, 0, 0, 255));
  r.run(500);
  const size_t n = r.enc.sent.size();
  r.drv.setFixture(10, fv(255, 0, 0, 0, 255));  // same: nothing
  r.run(500);
  TEST_ASSERT_EQUAL(n, r.enc.sent.size());
  // three changes before it gets a turn: only the last goes out (twice; it's already on)
  r.drv.setFixture(10, fv(255, 255, 0, 0, 0));
  r.drv.setFixture(10, fv(255, 0, 255, 0, 0));
  r.drv.setFixture(10, fv(255, 0, 0, 255, 0));
  r.run(500);
  TEST_ASSERT_EQUAL(n + 2, r.enc.sent.size());
  uint8_t want[10];
  sidus::hsi(want, 240, 100, 1000);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, r.enc.sent[n].second.data(), 10);
}

static void test_driver_off_and_round_robin() {
  Rig r;
  r.drv.setFixture(10, fv(255, 0, 0, 0, 255));
  r.drv.setFixture(11, fv(255, 0, 0, 0, 255));
  r.run(2000);
  // the two lights take turns: neither waits for the other's four messages
  TEST_ASSERT_EQUAL(8, r.enc.sent.size());
  TEST_ASSERT_NOT_EQUAL(r.enc.sent[0].first, r.enc.sent[1].first);
  const size_t n = r.enc.sent.size();
  r.drv.setFixture(11, fv(0, 0, 0, 0, 0));
  r.run(1000);
  TEST_ASSERT_EQUAL(n + 2, r.enc.sent.size());  // off, twice
  TEST_ASSERT_EQUAL_HEX16(0x0101, r.enc.sent[n].first);
  TEST_ASSERT_EQUAL_HEX8(0x8C, r.enc.type(n));
  TEST_ASSERT_EQUAL(0, r.enc.byte8(n));
  // and back on: power first
  r.drv.setFixture(11, fv(128, 0, 0, 0, 255));
  r.run(1000);
  TEST_ASSERT_EQUAL_HEX8(0x8C, r.enc.type(n + 2));
  TEST_ASSERT_EQUAL(1, r.enc.byte8(n + 2));
  TEST_ASSERT_EQUAL_HEX8(0x82, r.enc.type(r.enc.sent.size() - 1));
}

static void test_driver_refresh_and_no_keys() {
  Rig r;
  r.drv.tunables().refreshMs = 1500;
  r.drv.setFixture(10, fv(255, 0, 0, 0, 255));
  r.run(1000);
  TEST_ASSERT_EQUAL(4, r.enc.sent.size());
  r.run(2000);
  TEST_ASSERT_EQUAL(5, r.enc.sent.size());  // one refresh of the settled state
  TEST_ASSERT_EQUAL_HEX8(0x82, r.enc.type(4));
  r.run(5000);
  TEST_ASSERT_EQUAL(5, r.enc.sent.size());  // and only one
  // without keys nothing goes on air
  Rig q;
  q.enc.fail = true;
  q.drv.setFixture(10, fv(255, 0, 0, 0, 255));
  q.run(300);
  TEST_ASSERT_EQUAL(0, q.adv.started.size());
  TEST_ASSERT_TRUE(q.drv.status().errors > 0);
}

static void test_configure_keeps_state_and_rerenders() {
  Rig r;
  r.drv.setFixture(10, fv(255, 0, 0, 0, 255));
  r.run(1000);
  const size_t n = r.enc.sent.size();
  r.drv.configure({SidusLight{10, 0x0100, 5600, false}});  // light 11 gone, 10 unchanged
  r.run(1000);
  TEST_ASSERT_EQUAL(n, r.enc.sent.size());
  TEST_ASSERT_FALSE(r.drv.handles(11));
  // a new colour temperature: the light's state goes out again at it, with no new values
  r.drv.configure({SidusLight{10, 0x0100, 3200, false}});
  r.run(1000);
  TEST_ASSERT_EQUAL(n + 2, r.enc.sent.size());
  uint8_t want[10];
  sidus::cct(want, 3200, 1000);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, r.enc.sent[n].second.data(), 10);
}

// The router shares the radio: bulbs and Aputure lights take turns, never both on air
static void test_router_takes_turns() {
  FakeClock clock;
  FakeAdvertiser adv;
  adv.clock = &clock;
  FakeEncoder enc;
  BrMeshDriver mesh(adv, clock);
  SidusDriver sid(adv, clock, enc);
  RoutingDriver router(mesh, sid);
  const uint8_t key[4] = {1, 2, 3, 4};
  mesh.begin();
  mesh.setMeshKey(key);
  mesh.tunables().advDurationMs = 50;
  mesh.tunables().gapMs = 10;
  sid.tunables().refreshMs = 0;
  sid.configure({SidusLight{10, 0x0100, 5600, false}});
  uint32_t overlaps = 0;
  for (int step = 0; step < 40; step++) {
    // both keep changing, as in a fade
    router.setFixture(1, fv(static_cast<uint8_t>(10 + step), 255, 0, 0, 0));
    router.setFixture(2, fv(static_cast<uint8_t>(10 + step), 0, 255, 0, 0));
    router.setFixture(10, fv(static_cast<uint8_t>(10 + step), 0, 0, 0, 255));
    for (int i = 0; i < 100; i++) {
      router.tick();
      if (mesh.onAir() && sid.onAir()) overlaps++;
      clock.ms++;
    }
  }
  TEST_ASSERT_EQUAL(0, overlaps);
  // neither starves: both got plenty of air
  TEST_ASSERT_TRUE(enc.sent.size() > 15);
  TEST_ASSERT_TRUE(mesh.status().sends > 15);
}

static void test_config_aputure_lights() {
  NodeConfig c;
  const uint8_t dk[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
  TEST_ASSERT_EQUAL_HEX16(0x0100, nextSidusAddress(c));
  c.hasSidusKeys = true;
  for (int i = 0; i < 16; i++) c.sidusNetKey[i] = static_cast<uint8_t>(0xA0 + i), c.sidusAppKey[i] = static_cast<uint8_t>(i);
  TEST_ASSERT_TRUE(addLight(c, 1));
  const uint8_t id = addAputureLight(c, 0x0100, 2, dk, "3035");
  TEST_ASSERT_EQUAL(2, id);
  TEST_ASSERT_EQUAL_HEX16(0x0102, nextSidusAddress(c));
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(validateConfig(c, err), err.c_str());
  // stored with its secrets, it comes back whole
  const std::string stored = configToJson(c, true);
  NodeConfig back;
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(stored, back, err), err.c_str());
  TEST_ASSERT_TRUE(back.hasSidusKeys);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(c.sidusNetKey, back.sidusNetKey, 16);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(c.sidusAppKey, back.sidusAppKey, 16);
  TEST_ASSERT_EQUAL(2, back.fixtures.size());
  TEST_ASSERT_TRUE(back.fixtures[1].aputure);
  TEST_ASSERT_EQUAL_HEX16(0x0100, back.fixtures[1].meshAddr);
  TEST_ASSERT_EQUAL(2, back.fixtures[1].elements);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(dk, back.fixtures[1].devKey, 16);
  // the page's copy has no secrets; editing a light with it keeps them
  const std::string pub = configToJson(c, false);
  TEST_ASSERT_TRUE(pub.find("sidusNetKey") == std::string::npos);
  TEST_ASSERT_TRUE(pub.find("devKey") == std::string::npos);
  TEST_ASSERT_TRUE(pub.find("\"sidusKeysSet\":true") != std::string::npos);
  TEST_ASSERT_TRUE(applyConfigJson(
      "{\"fixtures\":[{\"id\":1,\"address\":1},{\"id\":2,\"address\":6,\"type\":\"aputure\",\"meshAddr\":256,\"kelvin\":3200}]}",
      c, err));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(dk, c.fixtures[1].devKey, 16);
  TEST_ASSERT_EQUAL(3200, c.fixtures[1].kelvin);
  TEST_ASSERT_EQUAL(2, c.fixtures[1].elements);
  // bad values are refused
  NodeConfig keep = c;
  TEST_ASSERT_FALSE(applyConfigJson("{\"fixtures\":[{\"id\":2,\"type\":\"aputure\",\"meshAddr\":256,\"kelvin\":500}]}", c, err));
  TEST_ASSERT_FALSE(applyConfigJson("{\"fixtures\":[{\"id\":2,\"type\":\"aputure\",\"meshAddr\":1}]}", c, err));  // the node's own
  TEST_ASSERT_FALSE(applyConfigJson("{\"fixtures\":[{\"id\":2,\"type\":\"lamp\"}]}", c, err));
  TEST_ASSERT_EQUAL(3200, c.fixtures[1].kelvin);
  // no keys, no Aputure light
  NodeConfig none;
  TEST_ASSERT_FALSE(applyConfigJson("{\"fixtures\":[{\"id\":2,\"type\":\"aputure\",\"meshAddr\":256}]}", none, err));
  (void)keep;
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_payload_vectors);
  RUN_TEST(test_checksum_and_fields);
  RUN_TEST(test_render_off_and_white);
  RUN_TEST(test_render_colour);
  RUN_TEST(test_render_ct_gm);
  RUN_TEST(test_driver_powers_on_then_sends_state_twice);
  RUN_TEST(test_driver_newest_wins_and_unchanged_is_skipped);
  RUN_TEST(test_driver_off_and_round_robin);
  RUN_TEST(test_driver_refresh_and_no_keys);
  RUN_TEST(test_configure_keeps_state_and_rerenders);
  RUN_TEST(test_router_takes_turns);
  RUN_TEST(test_config_aputure_lights);
  return UNITY_END();
}
