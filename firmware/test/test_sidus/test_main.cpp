// Aputure (Sidus Mesh) lights: the command payloads against the published vectors, how light
// values become commands, the driver's scheduling, and sharing the radio with BR Mesh.
#include <unity.h>

#include <string>

#include "../fakes.h"
#include "aether/battery_poll.h"
#include "aether/brmesh_driver.h"
#include "aether/config.h"
#include "aether/patch.h"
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
  // Runs the driver alone, as the router would with no bulbs (keep: and its keep-alives)
  void run(uint32_t ms, bool keep = false) {
    for (uint32_t i = 0; i < ms; i++) {
      drv.tick();
      if (!drv.onAir() && !drv.startNext() && keep) drv.startKeepAlive();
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
  // 0: it stays on, dark (powered down it jumps when it comes back), twice
  r.drv.setFixture(11, fv(0, 0, 0, 0, 0));
  r.run(1000);
  TEST_ASSERT_EQUAL(n + 2, r.enc.sent.size());
  TEST_ASSERT_EQUAL_HEX16(0x0101, r.enc.sent[n].first);
  uint8_t dark[10];
  sidus::cct(dark, 3200, 0);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(dark, r.enc.sent[n].second.data(), 10);
  for (size_t i = 0; i < r.enc.sent.size(); i++) TEST_ASSERT_FALSE(r.enc.type(i) == 0x8C && r.enc.byte8(i) == 0);
  // and back up: the level, no power message
  r.drv.setFixture(11, fv(128, 0, 0, 0, 255));
  r.run(1000);
  TEST_ASSERT_EQUAL(n + 4, r.enc.sent.size());
  TEST_ASSERT_EQUAL_HEX8(0x82, r.enc.type(n + 2));
}

// Sleep: it goes dark, then powers down (twice); 0 keeps it asleep, a level wakes it (on first)
static void test_driver_sleep() {
  Rig r;
  r.drv.setFixture(11, fv(128, 0, 0, 0, 255));
  r.run(1000);
  size_t n = r.enc.sent.size();
  r.drv.sleep(11);
  r.run(1000);
  TEST_ASSERT_EQUAL(n + 4, r.enc.sent.size());
  uint8_t dark[10];
  sidus::cct(dark, 3200, 0);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(dark, r.enc.sent[n].second.data(), 10);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(dark, r.enc.sent[n + 1].second.data(), 10);
  TEST_ASSERT_EQUAL_HEX8(0x8C, r.enc.type(n + 2));
  TEST_ASSERT_EQUAL(0, r.enc.byte8(n + 2));
  TEST_ASSERT_EQUAL_HEX8(0x8C, r.enc.type(n + 3));
  r.drv.setFixture(11, fv(0, 0, 0, 0, 255));  // 0: still asleep
  r.run(1000);
  TEST_ASSERT_EQUAL(n + 4, r.enc.sent.size());
  r.drv.fire(11);  // asleep: nothing
  r.run(500);
  TEST_ASSERT_EQUAL(n + 4, r.enc.sent.size());
  r.drv.setFixture(11, fv(200, 0, 0, 0, 255));  // a level wakes it
  r.run(1000);
  TEST_ASSERT_EQUAL(n + 8, r.enc.sent.size());
  TEST_ASSERT_EQUAL_HEX8(0x8C, r.enc.type(n + 4));
  TEST_ASSERT_EQUAL(1, r.enc.byte8(n + 4));
  TEST_ASSERT_EQUAL_HEX8(0x82, r.enc.type(n + 6));
  // a light never set, put to sleep: powered down, nothing else
  Rig q;
  q.drv.sleep(10);
  q.run(1000);
  TEST_ASSERT_EQUAL(2, q.enc.sent.size());
  TEST_ASSERT_EQUAL_HEX8(0x8C, q.enc.type(0));
  TEST_ASSERT_EQUAL(0, q.enc.byte8(0));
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

// An Aputure light that can't be sent to (no keys) doesn't hold the radio from the bulbs: it
// waits its retry time, the bulbs go, and it's sent once it can be
static void test_router_failing_sidus_lets_bulbs_go() {
  // The bulb's sends over 2 s of changes: with no Aputure light, and with one that can't be sent to
  struct Run {
    FakeClock clock;
    FakeAdvertiser adv;
    FakeEncoder enc;
    BrMeshDriver mesh{adv, clock};
    SidusDriver sid{adv, clock, enc};
    RoutingDriver router{mesh, sid};
    explicit Run(bool aputure) {
      adv.clock = &clock;
      enc.fail = true;
      const uint8_t key[4] = {1, 2, 3, 4};
      mesh.begin();
      mesh.setMeshKey(key);
      mesh.tunables().advDurationMs = 50;
      mesh.tunables().gapMs = 10;
      sid.tunables().refreshMs = 0;
      if (aputure) {
        sid.configure({SidusLight{10, 0x0100, 5600, false}});
        router.setFixture(10, fv(255, 0, 0, 0, 255));
      }
      for (int step = 0; step < 10; step++) {
        router.setFixture(1, fv(static_cast<uint8_t>(10 + step), 255, 0, 0, 0));
        for (int i = 0; i < 200; i++) router.tick(), clock.ms++;
      }
    }
  };
  Run alone(false), withFailing(true);
  TEST_ASSERT_TRUE(alone.mesh.status().sends >= 3);
  // the bulb loses at most a send or two to the Aputure light's tries
  TEST_ASSERT_TRUE(withFailing.mesh.status().sends + 2 >= alone.mesh.status().sends);
  Run &r = withFailing;
  TEST_ASSERT_EQUAL(0, r.enc.sent.size());
  TEST_ASSERT_TRUE(r.sid.stats().encodeFails >= 1);
  TEST_ASSERT_TRUE(r.sid.stats().encodeFails < 20);  // it waits between tries
  TEST_ASSERT_EQUAL(0, r.sid.stats().sends);
  // keys arrive: the light gets its state
  r.enc.fail = false;
  for (int i = 0; i < 2000; i++) r.router.tick(), r.clock.ms++;
  TEST_ASSERT_TRUE(r.enc.sent.size() >= 1);
  TEST_ASSERT_TRUE(r.sid.stats().sends >= 1);
}

// T-28: test_router_takes_turns only asked for "more than 15" each. In a 4 s fade both kinds of
// light get a fair share of the air (each at least a third of the messages), and a second after
// the fade stops each light holds its final value: the same as a rig that only ever had that value.
static void test_router_share_and_final_values() {
  struct R {
    FakeClock clock;
    FakeAdvertiser adv;
    FakeEncoder enc;
    BrMeshDriver mesh{adv, clock};
    SidusDriver sid{adv, clock, enc};
    RoutingDriver router{mesh, sid};
    R() {
      adv.clock = &clock;
      const uint8_t key[4] = {1, 2, 3, 4};
      mesh.begin();
      mesh.setMeshKey(key);
      mesh.tunables().advDurationMs = 50;
      mesh.tunables().gapMs = 10;
      sid.tunables().refreshMs = 0;
      sid.configure({SidusLight{10, 0x0100, 5600, false}});
    }
    void set(uint8_t level) {
      router.setFixture(1, fv(level, 255, 0, 0, 0));
      router.setFixture(2, fv(level, 0, 255, 0, 0));
      router.setFixture(10, fv(level, 0, 0, 0, 255));
    }
    void run(int ms) {
      for (int i = 0; i < ms; i++) router.tick(), clock.ms++;
    }
  };
  R r;
  for (int step = 0; step < 40; step++) r.set(static_cast<uint8_t>(10 + step)), r.run(100);
  const uint32_t bulbs = r.mesh.status().sends, aputure = r.sid.stats().sends, all = bulbs + aputure;
  TEST_ASSERT_TRUE_MESSAGE(bulbs * 3 >= all, (std::to_string(bulbs) + " of " + std::to_string(all)).c_str());
  TEST_ASSERT_TRUE_MESSAGE(aputure * 3 >= all, (std::to_string(aputure) + " of " + std::to_string(all)).c_str());
  r.run(1000);
  R end;  // the final value, and nothing before it
  end.set(10 + 39);
  end.run(1000);
  for (uint8_t id : {1, 2}) {
    LightCommand a, b;
    TEST_ASSERT_TRUE(r.mesh.lastSent(id, a));
    TEST_ASSERT_TRUE(end.mesh.lastSent(id, b));
    TEST_ASSERT_TRUE(a == b);
  }
  TEST_ASSERT_FALSE(r.enc.sent.empty());
  TEST_ASSERT_FALSE(end.enc.sent.empty());
  TEST_ASSERT_TRUE(r.enc.sent.back() == end.enc.sent.back());
}

// T-24: the battery asks. None while the lights keep changing; once they are still for 2 s, one
// ask a minute, each light in turn; a light that missed 3 asks only every 10th round; not ready
// (a job running) waits without losing the turn, and an ask that couldn't start goes again
static void test_battery_poll() {
  BatteryPoll p;
  uint8_t misses[3] = {0, 0, 0};
  bool aputure[3] = {true, false, true};  // light 1 is a bulb
  auto light = [&](size_t i, uint8_t &m) {
    m = misses[i];
    return aputure[i];
  };
  uint32_t now = 100000;
  // ten minutes of a busy show: nothing
  for (int s = 0; s < 600; s++, now += 1000) TEST_ASSERT_EQUAL(-1, p.pick(now, false, true, 3, light));
  // the last change at `still` (quiet counts from the last loop that saw one); still for 1.9 s:
  // nothing yet; at 2 s, light 0
  const uint32_t still = now;
  TEST_ASSERT_EQUAL(-1, p.pick(still, false, true, 3, light));
  TEST_ASSERT_EQUAL(-1, p.pick(still + 1, true, true, 3, light));
  TEST_ASSERT_EQUAL(-1, p.pick(still + 1999, true, true, 3, light));
  TEST_ASSERT_EQUAL(0, p.pick(still + 2000, true, true, 3, light));
  p.asked(still + 2000, true);
  now = still + 2000;
  TEST_ASSERT_EQUAL(-1, p.pick(now + 59999, true, true, 3, light));  // once a minute
  // a job running when its minute comes: it waits, and light 2 is next after
  TEST_ASSERT_EQUAL(-1, p.pick(now + 60000, true, false, 3, light));
  TEST_ASSERT_EQUAL(2, p.pick(now + 60001, true, true, 3, light));
  // couldn't start: the same light again
  p.asked(now + 60001, false);
  TEST_ASSERT_EQUAL(2, p.pick(now + 60002, true, true, 3, light));
  p.asked(now + 60002, true);
  now += 60002;
  TEST_ASSERT_EQUAL(0, p.pick(now + 60000, true, true, 3, light));  // round and round
  p.asked(now + 60000, true);
  now += 60000;
  // light 2 switched off (3 asks missed): skipped, except every 10th round
  misses[2] = 3;
  int asks2 = 0;
  for (int r = 0; r < 20; r++) {
    now += 60000;
    const int i = p.pick(now, true, true, 3, light);
    if (i == 2) asks2++;
    if (i >= 0) p.asked(now, true);
  }
  TEST_ASSERT_TRUE(asks2 >= 1 && asks2 <= 3);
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

// ---- 0.19.0: native RGB and built-in effects ------------------------------------------------------

static uint32_t getBits(const uint8_t *p, int pos, int width) {
  uint32_t v = 0;
  for (int b = 0; b < width; b++) v |= static_cast<uint32_t>((p[(pos + b) / 8] >> ((pos + b) % 8)) & 1) << b;
  return v;
}

// OpenClapper's vectors (Apache-2.0), made by wesbos/amaran-BLE-control's encoder (MIT), which
// is verified on amaran lights
static void test_openclapper_vectors() {
  uint8_t p[10];
  sidus::intensity(p, 500);
  expectPayload("0c000000000000007d8f", p);
  sidus::intensity(p, 1000);
  expectPayload("8900000000000000fa8f", p);
  sidus::cct(p, 3200, 500, 0);
  expectPayload("54000000004001147d82", p);
  sidus::cct(p, 5600, 1000, -10);
  expectPayload("9f00000000000023fa82", p);
  sidus::cct(p, 6500, 7, 10);
  expectPayload("8d0000000080a2e80182", p);
  sidus::cct(p, 4300, 250, 3);
  expectPayload("db00000000a0e19a3e82", p);
  sidus::hsi(p, 0, 100, 1000);
  expectPayload("9400000000001900fa81", p);
  sidus::hsi(p, 240, 50, 300);
  expectPayload("7600000000800c1e4b81", p);
  sidus::hsi(p, 359, 1, 1);
  expectPayload("0d0000000040e06c0081", p);
  // Stopping an effect
  sidus::effectOff(p);
  expectPayload("96000000000000000f87", p);
}

// Above 10 000 K: the tens over 1000 with bit 42 set (0.18 sent the 10-bit truncation)
static void test_cct_above_10000() {
  uint8_t p[10];
  sidus::cct(p, 12000, 1000);
  TEST_ASSERT_EQUAL(1, getBits(p, 42, 1));
  TEST_ASSERT_EQUAL(200, getBits(p, 52, 10));
  sidus::cct(p, 10000, 1000);
  TEST_ASSERT_EQUAL(0, getBits(p, 42, 1));
  TEST_ASSERT_EQUAL(1000, getBits(p, 52, 10));
  sidus::cct(p, 20000, 1000);
  TEST_ASSERT_EQUAL(1, getBits(p, 42, 1));
  TEST_ASSERT_EQUAL(1000, getBits(p, 52, 10));
}

// The reference effect table (neyako/amaran-hacs effects.py, MIT, from Sidus Link): code, the
// default fields as an 80-bit value, the intensity bit. Built here as two 64-bit halves, apart
// from the encoder's own bit packing.
struct U80 {
  uint64_t lo = 0, hi = 0;
  U80 operator|(const U80 &o) const { return U80{lo | o.lo, hi | o.hi}; }
};
static U80 F(uint64_t v, int at) {
  U80 r;
  if (at >= 64) r.hi = v << (at - 64);
  else r.lo = v << at, r.hi = at ? v >> (64 - at) : 0;
  return r;
}
static void test_effects_match_reference_table() {
  typedef U80 u128;
  struct Ref {
    uint8_t code;
    u128 fields;
    int ibit;
  };
  const Ref ref[15] = {
      {0, F(5, 50), 54},
      {1, F(10, 33) | F(560, 40) | F(5, 50), 54},
      {2, F(5, 27) | F(2, 31) | F(10, 33) | F(560, 40) | F(5, 50), 54},
      {3, F(5, 50), 54},
      {4, F(5, 50), 54},
      {5, F(5, 50), 54},
      {6, F(2, 28) | F(100, 30) | F(5, 56) | F(1, 60), 46},
      {7, F(1, 28) | F(100, 30) | F(5, 56) | F(1, 60), 46},
      {8, F(5, 24) | F(2, 28) | F(100, 30) | F(5, 56) | F(1, 60), 46},
      {9, F(5, 24) | F(2, 28) | F(100, 30) | F(5, 56) | F(1, 60), 46},
      {10, F(18, 21) | F(2, 28) | F(100, 30) | F(5, 56) | F(1, 60), 46},
      {11, F(2, 46) | F(5, 50), 54},
      {12, F(100, 43) | F(5, 50), 54},
      {13, F(100, 43) | F(5, 50), 54},
      {14, F(5, 50), 54},
  };
  for (const Ref &r : ref)
    for (uint16_t v : {1000, 500, 50}) {
      const u128 all = F(0x87, 72) | F(r.code, 64) | r.fields | F(1, 8) | F(v, r.ibit);
      uint8_t want[10];
      for (int k = 0; k < 10; k++) want[k] = static_cast<uint8_t>(k < 8 ? all.lo >> (8 * k) : all.hi >> (8 * (k - 8)));
      uint8_t sum = 0;
      for (int k = 1; k < 10; k++) sum = static_cast<uint8_t>(sum + want[k]);
      want[0] = sum;
      // Strobe, Explosion, Faulty bulb and Pulsing's presets are the colour form, red at full
      // saturation
      sidus::EffectLook look;
      look.colour = r.code >= 6 && r.code <= 9;
      uint8_t p[10];
      sidus::effect(p, r.code, v, 0, look);
      TEST_ASSERT_EQUAL_HEX8_ARRAY_MESSAGE(want, p, 10, sidus::effectName(r.code));
    }
  TEST_ASSERT_EQUAL_STRING("Candle", sidus::effectName(4));
  TEST_ASSERT_EQUAL_STRING("", sidus::effectName(15));
}

static void test_effect_settings() {
  uint8_t p[10];
  sidus::EffectLook look;
  // Frequency: its field, clamped to the effect's top step (Paparazzi stops at 10)
  sidus::effect(p, 4, 700, 9, look);
  TEST_ASSERT_EQUAL(9, getBits(p, 50, 4));
  TEST_ASSERT_EQUAL(700, getBits(p, 54, 10));
  sidus::effect(p, 1, 700, 11, look);
  TEST_ASSERT_EQUAL(10, getBits(p, 50, 4));
  // White effects take the white's temperature: Paparazzi at 3200 K, Lightning above 10 000 K
  look.kelvin = 3200;
  sidus::effect(p, 1, 1000, 0, look);
  TEST_ASSERT_EQUAL(320, getBits(p, 40, 10));
  TEST_ASSERT_EQUAL(0, getBits(p, 30, 1));
  look.kelvin = 12000;
  sidus::effect(p, 2, 1000, 0, look);
  TEST_ASSERT_EQUAL(200, getBits(p, 40, 10));
  TEST_ASSERT_EQUAL(1, getBits(p, 24, 1));
  // Faulty bulb in white (mode 0: kelvin at 36, speed at 23) and in a colour (mode 1)
  look.kelvin = 3200;
  sidus::effect(p, 8, 400, 3, look);
  TEST_ASSERT_EQUAL(0, getBits(p, 60, 4));
  TEST_ASSERT_EQUAL(320, getBits(p, 36, 10));
  TEST_ASSERT_EQUAL(5, getBits(p, 23, 4));
  TEST_ASSERT_EQUAL(3, getBits(p, 56, 4));
  TEST_ASSERT_EQUAL(400, getBits(p, 46, 10));
  look.colour = true, look.hue = 200, look.sat = 60;
  sidus::effect(p, 9, 1000, 11, look);
  TEST_ASSERT_EQUAL(1, getBits(p, 60, 4));
  TEST_ASSERT_EQUAL(200, getBits(p, 37, 9));
  TEST_ASSERT_EQUAL(60, getBits(p, 30, 7));
  TEST_ASSERT_EQUAL(11, getBits(p, 56, 4));
  // Strobe and Explosion flash the look's colour, or white (saturation 0), in colour mode
  sidus::effect(p, 6, 1000, 0, look);
  TEST_ASSERT_EQUAL(1, getBits(p, 60, 4));
  TEST_ASSERT_EQUAL(2, getBits(p, 28, 2));
  TEST_ASSERT_EQUAL(200, getBits(p, 37, 9));
  TEST_ASSERT_EQUAL(60, getBits(p, 30, 7));
  look.colour = false;
  sidus::effect(p, 7, 1000, 0, look);
  TEST_ASSERT_EQUAL(1, getBits(p, 60, 4));
  TEST_ASSERT_EQUAL(1, getBits(p, 28, 2));
  TEST_ASSERT_EQUAL(0, getBits(p, 30, 7));
  TEST_ASSERT_EQUAL(0, getBits(p, 37, 9));
  // A rate (0-255) to a step and back: 0 = the default, then 1 to 11, and every step survives
  TEST_ASSERT_EQUAL(0, fxStepOfRate(0));
  TEST_ASSERT_EQUAL(1, fxStepOfRate(1));
  TEST_ASSERT_EQUAL(11, fxStepOfRate(255));
  TEST_ASSERT_EQUAL(6, fxStepOfRate(128));
  for (uint8_t s = 0; s <= 11; s++) TEST_ASSERT_EQUAL(s, fxStepOfRate(fxRateOfStep(s)));
  TEST_ASSERT_EQUAL(255, fxRateOfStep(11));
  FixtureValues fv1;
  fv1.setFx(15, 11);
  TEST_ASSERT_EQUAL(15, fv1.fxEffect());
  TEST_ASSERT_EQUAL(11, fv1.fxStep());
  fv1.setFx(16, 12);  // out of range: none, the top step
  TEST_ASSERT_EQUAL(0, fv1.fxEffect());
  TEST_ASSERT_EQUAL(11, fv1.fxStep());
}

static void test_native_rgb() {
  uint8_t p[10];
  sidus::rgb(p, 1000, 0, 500, 300);
  TEST_ASSERT_EQUAL_HEX8(0x84, p[9]);
  TEST_ASSERT_EQUAL(1, getBits(p, 8, 1));
  TEST_ASSERT_EQUAL(300, getBits(p, 12, 10));
  TEST_ASSERT_EQUAL(0, getBits(p, 22, 20));  // the whites
  TEST_ASSERT_EQUAL(500, getBits(p, 42, 10));
  TEST_ASSERT_EQUAL(0, getBits(p, 52, 10));
  TEST_ASSERT_EQUAL(1000, getBits(p, 62, 10));
  uint8_t sum = 0;
  for (int i = 1; i < 10; i++) sum = static_cast<uint8_t>(sum + p[i]);
  TEST_ASSERT_EQUAL_HEX8(sum, p[0]);
  // render: a colour goes as RGB (channels rounded up, as Sidus Link does; intensity from dim),
  // white stays CCT
  TEST_ASSERT_TRUE(sidus::render(fv(128, 255, 64, 0, 0), 5600, false, p, true));
  TEST_ASSERT_EQUAL_HEX8(0x84, p[9]);
  TEST_ASSERT_EQUAL(1000, getBits(p, 62, 10));
  TEST_ASSERT_EQUAL(251, getBits(p, 52, 10));  // ceil(64 * 1000 / 255)
  TEST_ASSERT_EQUAL(502, getBits(p, 12, 10));
  TEST_ASSERT_TRUE(sidus::render(fv(255, 0, 0, 0, 255), 5600, false, p, true));
  TEST_ASSERT_EQUAL_HEX8(0x82, p[9]);
}

static void test_render_effect() {
  uint8_t p[10];
  FixtureValues v = fv(255, 0, 0, 0, 0);  // no colour or white: an effect still runs
  v.setFx(5, 0);                           // Candle
  TEST_ASSERT_TRUE(sidus::render(v, 3200, false, p));
  TEST_ASSERT_EQUAL_HEX8(0x87, p[9]);
  TEST_ASSERT_EQUAL(4, p[8]);
  TEST_ASSERT_EQUAL(1000, getBits(p, 54, 10));
  TEST_ASSERT_EQUAL(5, getBits(p, 50, 4));  // the default frequency
  v.dim = 0;
  TEST_ASSERT_FALSE(sidus::render(v, 3200, false, p));  // dim 0 is off, effect or not
  // Pulsing in a colour takes it
  v = fv(255, 0, 0, 255, 0);
  v.setFx(10, 11);
  TEST_ASSERT_TRUE(sidus::render(v, 5600, false, p));
  TEST_ASSERT_EQUAL(9, p[8]);
  TEST_ASSERT_EQUAL(1, getBits(p, 60, 4));
  TEST_ASSERT_EQUAL(240, getBits(p, 37, 9));
  TEST_ASSERT_EQUAL(11, getBits(p, 56, 4));
  // a step alone, no effect: plain light
  v = fv(255, 0, 0, 0, 255);
  v.setFx(0, 7);
  TEST_ASSERT_TRUE(sidus::render(v, 5600, false, p));
  TEST_ASSERT_EQUAL_HEX8(0x82, p[9]);
}

static void test_driver_effect_then_white() {
  Rig r;
  r.drv.configure({SidusLight{10, 0x0100, 5600, false, false}});
  FixtureValues v = fv(255, 0, 0, 0, 255);
  v.setFx(4, 0);  // TV
  r.drv.setFixture(10, v);
  r.run(1000);
  // on (twice), the effect (twice)
  TEST_ASSERT_EQUAL(4, r.enc.sent.size());
  TEST_ASSERT_EQUAL_HEX8(0x8C, r.enc.type(1));
  TEST_ASSERT_EQUAL_HEX8(0x87, r.enc.type(2));
  TEST_ASSERT_EQUAL(3, r.enc.byte8(2));
  TEST_ASSERT_EQUAL_HEX8(0x87, r.enc.type(3));
  // An effect isn't refreshed (sent again it could start over); plain light would be
  r.drv.tunables().refreshMs = 200;
  r.run(2000);
  TEST_ASSERT_EQUAL(4, r.enc.sent.size());
  // Back to white: the effect is stopped first, then the white
  r.drv.setFixture(10, fv(255, 0, 0, 0, 255));
  r.run(1000);
  TEST_ASSERT_TRUE(r.enc.sent.size() >= 8);
  TEST_ASSERT_EQUAL_HEX8(0x87, r.enc.type(4));
  TEST_ASSERT_EQUAL(15, r.enc.byte8(4));
  TEST_ASSERT_EQUAL_HEX8(0x87, r.enc.type(5));
  TEST_ASSERT_EQUAL_HEX8(0x82, r.enc.type(6));
  TEST_ASSERT_EQUAL_HEX8(0x82, r.enc.type(7));
  // Nothing sends a dimming curve (0x88)
  for (size_t i = 0; i < r.enc.sent.size(); i++) TEST_ASSERT_NOT_EQUAL(0x88, r.enc.type(i));
}

// Fire sends the light's effect again (Explosion bursts once per message); a light on plain
// light ignores it
static void test_driver_fire() {
  Rig r;
  r.drv.configure({SidusLight{10, 0x0100, 5600, false, false}});
  r.drv.tunables().refreshMs = 0;  // only what fire sends
  r.drv.setFixture(10, fv(255, 0, 0, 0, 255));
  r.run(1000);
  size_t n = r.enc.sent.size();
  r.drv.fire(10);  // plain white: nothing
  r.run(1000);
  TEST_ASSERT_EQUAL(n, r.enc.sent.size());
  FixtureValues v = fv(255, 0, 0, 0, 255);
  v.setFx(8, 0);  // Explosion
  r.drv.setFixture(10, v);
  r.run(1000);
  n = r.enc.sent.size();
  TEST_ASSERT_EQUAL_HEX8(0x87, r.enc.type(n - 1));
  TEST_ASSERT_EQUAL(7, r.enc.byte8(n - 1));
  r.drv.fire(10);
  r.run(1000);
  TEST_ASSERT_EQUAL(n + 2, r.enc.sent.size());  // the effect again, twice
  TEST_ASSERT_EQUAL_HEX8(0x87, r.enc.type(n));
  TEST_ASSERT_EQUAL(7, r.enc.byte8(n));
  TEST_ASSERT_TRUE(r.enc.sent[n].second == r.enc.sent[n - 1].second);
  r.drv.fire(99);  // not ours: nothing
  r.run(500);
  TEST_ASSERT_EQUAL(n + 2, r.enc.sent.size());
  TEST_ASSERT_TRUE(fxOneShot(8));
  TEST_ASSERT_FALSE(fxOneShot(5));
}

// Battery: the getter, and the light's answer (from the Sidus app's own layout)
static void test_battery() {
  uint8_t p[10];
  sidus::batteryAsk(p);
  const uint8_t ask[10] = {0x0a, 0, 0, 0, 0, 0, 0, 0, 0, 0x0a};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(ask, p, 10);
  const uint8_t onBattery[10] = {0xd5, 0x00, 0x00, 0x2c, 0x9b, 0xe8, 0x1c, 0x00, 0x00, 0x0a};
  sidus::Battery b;
  TEST_ASSERT_TRUE(sidus::parseBattery(onBattery, b));
  TEST_ASSERT_EQUAL(77, b.pct);
  TEST_ASSERT_EQUAL(300, b.minutes);
  TEST_ASSERT_EQUAL(7400, b.mv);
  TEST_ASSERT_EQUAL(0, b.extMv);
  TEST_ASSERT_FALSE(b.cable());
  const uint8_t onCable[10] = {0xa7, 0x00, 0x00, 0x2c, 0x9b, 0xe8, 0x1c, 0x98, 0x3a, 0x0a};
  TEST_ASSERT_TRUE(sidus::parseBattery(onCable, b));
  TEST_ASSERT_EQUAL(15000, b.extMv);
  TEST_ASSERT_TRUE(b.cable());
  uint8_t bad[10];
  memcpy(bad, onBattery, 10);
  bad[0] ^= 1;  // checksum
  TEST_ASSERT_FALSE(sidus::parseBattery(bad, b));
  sidus::intensity(bad, 100);  // another message
  TEST_ASSERT_FALSE(sidus::parseBattery(bad, b));
}

// A state's copy waits a moment, so in a fade each step goes once and only the last twice
static void test_driver_copy_waits() {
  Rig r;
  r.drv.setFixture(10, fv(255, 0, 0, 0, 255));
  r.run(1000);
  const size_t n = r.enc.sent.size();
  for (int k = 1; k <= 20; k++) {
    r.drv.setFixture(10, fv(static_cast<uint8_t>(255 - k * 5), 0, 0, 0, 255));
    r.run(70);
  }
  r.run(1000);
  TEST_ASSERT_EQUAL(n + 21, r.enc.sent.size());
  for (size_t k = n + 1; k + 1 < r.enc.sent.size(); k++)
    TEST_ASSERT_FALSE(r.enc.sent[k].second == r.enc.sent[k - 1].second);
  TEST_ASSERT_TRUE(r.enc.sent.back().second == r.enc.sent[r.enc.sent.size() - 2].second);
}

static void test_fx_dmx_channel_and_config() {
  TEST_ASSERT_EQUAL(0, fxFromDmx(0));
  TEST_ASSERT_EQUAL(0, fxFromDmx(9));
  TEST_ASSERT_EQUAL(1, fxFromDmx(10));
  TEST_ASSERT_EQUAL(1, fxFromDmx(25));
  TEST_ASSERT_EQUAL(2, fxFromDmx(26));
  TEST_ASSERT_EQUAL(15, fxFromDmx(249));
  TEST_ASSERT_EQUAL(0, fxFromDmx(250));
  // 9ch: Ch7 then the effect and its rate
  Patch pt;
  PatchedFixture f;
  f.lightId = 3, f.universe = 1, f.address = 1, f.personality = Personality::Ch9;
  TEST_ASSERT_TRUE(pt.add(f));
  const uint8_t dmx[9] = {255, 0, 0, 0, 255, 0, 0, 74, 200};
  FixtureValues v;
  TEST_ASSERT_TRUE(pt.decode(0, dmx, 9, v));
  TEST_ASSERT_EQUAL(5, v.fxEffect());
  TEST_ASSERT_EQUAL(fxStepOfRate(200), v.fxStep());
  // An Aputure light's colour: stored, sent back, checked
  NodeConfig c;
  c.hasSidusKeys = true;
  const uint8_t dk[16] = {1};
  addAputureLight(c, 0x0100, 1, dk, "3035");
  std::string err;
  TEST_ASSERT_FALSE(c.fixtures[0].sidusRgb);
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson("{\"fixtures\":[{\"id\":1,\"address\":1,\"personality\":\"9ch\",\"type\":\"aputure\","
                                           "\"meshAddr\":256,\"colour\":\"rgb\"}]}",
                                           c, err),
                           err.c_str());
  TEST_ASSERT_TRUE(c.fixtures[0].sidusRgb);
  NodeConfig back;
  back.hasSidusKeys = true;
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(configToJson(c, true), back, err), err.c_str());
  TEST_ASSERT_TRUE(back.fixtures[0].sidusRgb);
  TEST_ASSERT_TRUE(back.fixtures[0].personality == Personality::Ch9);
  TEST_ASSERT_FALSE(applyConfigJson("{\"fixtures\":[{\"id\":1,\"type\":\"aputure\",\"meshAddr\":256,\"colour\":\"xy\"}]}", c, err));
  TEST_ASSERT_TRUE(c.fixtures[0].sidusRgb);
}

// ---- the radio hand-off, sequence numbers and addresses (0.19.18) -------------------------------

// A job asks, the loop grants on its next pass, the job says when it's done
static void test_air_handoff() {
  AirHandoff a;
  int stops = 0;
  auto stop = [&] { stops++; };
  TEST_ASSERT_TRUE(a.loop(stop));  // nobody wants it: the light drivers send
  a.ask();
  TEST_ASSERT_FALSE(a.granted());
  TEST_ASSERT_FALSE(a.loop(stop));  // handed over: the light drivers hold off
  TEST_ASSERT_TRUE(a.granted());
  TEST_ASSERT_EQUAL(1, stops);
  TEST_ASSERT_FALSE(a.loop(stop));
  TEST_ASSERT_EQUAL(1, stops);  // (what was on air is stopped once)
  a.done();
  TEST_ASSERT_TRUE(a.loop(stop));
  TEST_ASSERT_FALSE(a.granted());
}

// A job that gives up waiting (the loop was busy for 2 s), or whose radio command failed, hands
// back. It used to leave the radio asked for: the light drivers never ran again until a restart.
static void test_air_handoff_given_up() {
  AirHandoff a;
  int stops = 0;
  auto stop = [&] { stops++; };
  a.ask();
  a.done();  // gave up before the loop came round
  for (int i = 0; i < 5; i++) TEST_ASSERT_TRUE(a.loop(stop));
  TEST_ASSERT_EQUAL(0, stops);
  // granted, then the radio wouldn't listen: handed back, and the next job is granted afresh
  a.ask();
  TEST_ASSERT_FALSE(a.loop(stop));
  a.done();
  TEST_ASSERT_TRUE(a.loop(stop));
  a.ask();
  TEST_ASSERT_FALSE(a.granted());   // must be granted afresh
  TEST_ASSERT_FALSE(a.loop(stop));  // and the lights' send is stopped again first
  TEST_ASSERT_EQUAL(2, stops);
  TEST_ASSERT_TRUE(a.granted());
  a.done();
  TEST_ASSERT_TRUE(a.loop(stop));
}

static void test_sequence_numbers_run_out() {
  TEST_ASSERT_FALSE(sidusSeqSpent(1));
  TEST_ASSERT_FALSE(sidusSeqSpent(0xC00000));
  TEST_ASSERT_FALSE(sidusSeqSpent(kSidusSeqLimit - 257));
  TEST_ASSERT_TRUE(sidusSeqSpent(kSidusSeqLimit - 256));  // a little before the last, so none is ever reused
  TEST_ASSERT_TRUE(sidusSeqSpent(kSidusSeqLimit));
  TEST_ASSERT_TRUE(sidusSeqSpent(0x2000000));
}

// A node moves to a fresh address when its numbers run out, or when its keys and address came
// from a backup or a cluster (the lights remember how far that address counted). An address a
// node has sent from is never taken again, by that node or another, whether or not its owner is
// switched on.
static void test_fresh_sidus_address() {
  NodeConfig c;
  c.sidusAddr = 1;
  TEST_ASSERT_EQUAL(2, freshSidusAddr(c, {}));          // not its own
  TEST_ASSERT_EQUAL(4, freshSidusAddr(c, {2, 3}));      // not another member's
  useSidusAddr(c, 1);
  c.sidusAddr = 2;
  TEST_ASSERT_EQUAL(3, freshSidusAddr(c, {}));          // not the one it left
  useSidusAddr(c, 2);
  TEST_ASSERT_FALSE(useSidusAddr(c, 2));              // (once)
  useSidusAddr(c, 0);
  useSidusAddr(c, 300);
  TEST_ASSERT_EQUAL(2, static_cast<int>(c.sidusUsed.size()));
  c.sidusAddr = 3;
  TEST_ASSERT_EQUAL(5, freshSidusAddr(c, {4}));
  // the list travels with the settings (so a spare, and the cluster's other members, respect it)
  NodeConfig back;
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(configToJson(c, true), back, err), err.c_str());
  TEST_ASSERT_EQUAL(2, static_cast<int>(back.sidusUsed.size()));
  TEST_ASSERT_TRUE(sharedConfigJson(c).find("sidusUsed") != std::string::npos);
  // and only grows: settings from a member that retired another one add to it
  TEST_ASSERT_TRUE(applyConfigJson("{\"sidusUsed\":[7]}", back, err));
  TEST_ASSERT_EQUAL(3, static_cast<int>(back.sidusUsed.size()));
  TEST_ASSERT_TRUE(applyConfigJson("{\"sidusUsed\":[]}", back, err));
  TEST_ASSERT_EQUAL(3, static_cast<int>(back.sidusUsed.size()));
  back.sidusAddr = 3;
  TEST_ASSERT_EQUAL(4, freshSidusAddr(back, {}));  // 1, 2 retired, 3 its own; 7 is skipped later
  back.sidusAddr = 6;
  TEST_ASSERT_EQUAL(8, freshSidusAddr(back, {3, 4, 5}));
  // kept in order, whatever order they were added in (every member writes the same text)
  NodeConfig o;
  TEST_ASSERT_TRUE(useSidusAddr(o, 9));
  TEST_ASSERT_TRUE(useSidusAddr(o, 3));
  TEST_ASSERT_TRUE(useSidusAddr(o, 5));
  TEST_ASSERT_EQUAL(3, o.sidusUsed[0]);
  TEST_ASSERT_EQUAL(5, o.sidusUsed[1]);
  TEST_ASSERT_EQUAL(9, o.sidusUsed[2]);
  // A member that knows of addresses the sender doesn't keeps them and says so: it publishes the
  // joined list. (Without that, a node that was off while another took its address... never told.)
  bool more = false;
  TEST_ASSERT_TRUE_MESSAGE(applySharedConfigJson(sharedConfigJson(c), o, err, &more), err.c_str());
  TEST_ASSERT_TRUE(more);  // c's list is 1, 2: ours had 3, 5, 9
  TEST_ASSERT_EQUAL(5, static_cast<int>(o.sidusUsed.size()));
  TEST_ASSERT_TRUE_MESSAGE(applySharedConfigJson(sharedConfigJson(o), o, err, &more), err.c_str());
  TEST_ASSERT_FALSE(more);
  NodeConfig fresh;
  TEST_ASSERT_TRUE_MESSAGE(applySharedConfigJson(sharedConfigJson(o), fresh, err, &more), err.c_str());
  TEST_ASSERT_FALSE(more);
  TEST_ASSERT_EQUAL(5, static_cast<int>(fresh.sidusUsed.size()));
  TEST_ASSERT_FALSE(applyConfigJson("{\"sidusUsed\":[0]}", back, err));
  TEST_ASSERT_FALSE(applyConfigJson("{\"sidusUsed\":[256]}", back, err));
  // none left
  NodeConfig full;
  full.sidusAddr = 255;
  for (uint16_t a = 1; a <= 254; a++) useSidusAddr(full, a);
  TEST_ASSERT_EQUAL(0, freshSidusAddr(full, {}));
}

// Restoring a backup replaced the settings' list of used sender addresses with the backup's older
// one, so the node could move back to an address the lights had heard it count on, and start
// from 1 there: the lights then ignored it for as long as it took to count past where it had
// been. What the node knows is now kept through a restore, and each board keeps its own record.
static void test_a_restore_keeps_the_used_addresses() {
  NodeConfig backup;  // taken when the node sent from address 1
  backup.hasSidusKeys = true;
  backup.sidusNetKey[0] = 0x5A;
  backup.sidusAddr = 1;
  useSidusAddr(backup, 1);
  NodeConfig now = backup;  // since then it moved to address 2 and counted up there
  now.sidusAddr = 2;
  useSidusAddr(now, 2);
  NodeConfig restored = backup;
  TEST_ASSERT_EQUAL(2, freshSidusAddr(restored, {}));  // what went wrong: 2 looked free again
  keepSidusUsed(now, restored);
  TEST_ASSERT_EQUAL(1, restored.sidusAddr);  // the backup's own settings stand
  TEST_ASSERT_EQUAL(2, static_cast<int>(restored.sidusUsed.size()));
  TEST_ASSERT_EQUAL(3, freshSidusAddr(restored, {}));
  // a backup of another Sidus network is another matter: its addresses are its own
  NodeConfig other = backup;
  other.sidusNetKey[0] = 0x11;
  keepSidusUsed(now, other);
  TEST_ASSERT_EQUAL(1, static_cast<int>(other.sidusUsed.size()));
  NodeConfig noKeys;
  keepSidusUsed(now, noKeys);
  TEST_ASSERT_EQUAL(0, static_cast<int>(noKeys.sidusUsed.size()));

  // the board's own record: every address it has sent from, whatever the settings say
  SidusSent sent;
  TEST_ASSERT_FALSE(sent.has(2));
  sent.add(2);
  sent.add(255);
  sent.add(0);    // not addresses a node can have
  sent.add(256);
  TEST_ASSERT_TRUE(sent.has(2));
  TEST_ASSERT_TRUE(sent.has(255));
  TEST_ASSERT_FALSE(sent.has(0));
  TEST_ASSERT_FALSE(sent.has(1));
  std::vector<uint16_t> inUse;
  sent.addTo(inUse);
  TEST_ASSERT_EQUAL(2, static_cast<int>(inUse.size()));
  TEST_ASSERT_EQUAL(3, freshSidusAddr(backup, inUse));  // 1 is its own, 2 it has sent from before
  sent.clear();
  TEST_ASSERT_FALSE(sent.has(2));
}

// When a board must move to a fresh sender address: every way its keys can turn up
static void test_when_a_board_moves_address() {
  uint8_t mine[16] = {1, 2, 3}, theirs[16] = {9, 9, 9};
  const uint32_t none = sidusFingerprint(false, mine, 1), own = sidusFingerprint(true, mine, 1);
  TEST_ASSERT_EQUAL_UINT32(0, none);
  TEST_ASSERT_TRUE(own != 0);
  TEST_ASSERT_TRUE(own != sidusFingerprint(true, mine, 2));     // another address
  TEST_ASSERT_TRUE(own != sidusFingerprint(true, mine, 257));   // (both bytes of it)
  TEST_ASSERT_TRUE(own != sidusFingerprint(true, theirs, 1));   // another network
  // the first start of 0.19.18 or later, with keys or without: what it has is its own
  TEST_ASSERT_TRUE(sidusAddrState(false, 0, own) == SidusAddr::RecordAsOwn);
  TEST_ASSERT_TRUE(sidusAddrState(false, 0, none) == SidusAddr::RecordAsOwn);
  // every start after that with nothing changed, keys or none
  TEST_ASSERT_TRUE(sidusAddrState(true, own, own) == SidusAddr::Own);
  TEST_ASSERT_TRUE(sidusAddrState(true, none, none) == SidusAddr::Own);
  // a board with no keys is given the cluster's, or a backup is restored onto a spare
  TEST_ASSERT_TRUE(sidusAddrState(true, none, sidusFingerprint(true, theirs, 1)) == SidusAddr::Move);
  // a backup from another node onto one that has keys: other keys, or the same keys and another address
  TEST_ASSERT_TRUE(sidusAddrState(true, own, sidusFingerprint(true, theirs, 1)) == SidusAddr::Move);
  TEST_ASSERT_TRUE(sidusAddrState(true, own, sidusFingerprint(true, mine, 4)) == SidusAddr::Move);
  // the keys are removed (a factory reset keeps the mark's storage): forgotten, not "move"
  TEST_ASSERT_TRUE(sidusAddrState(true, own, none) == SidusAddr::Forget);
}

// "sidus scan N" has the radio for N seconds and no light is sent to meanwhile: N is held to
// 1-30 s (scan 2000000 used to stop a node's output for 23 days)
// A-107, O-19: a light that missed a message (out of range, switched on later) stayed wrong until
// the value changed. A settled light now gets what it holds again when the air is quiet: its state,
// or Off asleep; an effect never (sent again it could start over).
static void test_keep_alive() {
  Rig r;
  r.drv.tunables().keepAliveMs = 15000;
  r.drv.setFixture(10, fv(255, 0, 0, 0, 255));
  r.run(1000, true);
  TEST_ASSERT_EQUAL(4, r.enc.sent.size());  // on, on, the state, the state
  const std::vector<uint8_t> state = r.enc.sent[3].second;
  r.run(60000, true);
  const size_t ka = r.enc.sent.size() - 4;
  TEST_ASSERT_TRUE(ka >= 3 && ka <= 4);  // one every 15 s
  TEST_ASSERT_EQUAL_UINT32(ka, r.drv.stats().keepAlives);
  for (size_t i = 4; i < r.enc.sent.size(); i++) {
    TEST_ASSERT_EQUAL_HEX16(0x0100, r.enc.sent[i].first);  // light 11 was never set: nothing
    TEST_ASSERT_TRUE(r.enc.sent[i].second == state);
  }
  // not while it's being sent to: a change goes out, and the next keep-alive is 15 s after it
  r.drv.setFixture(10, fv(128, 0, 0, 0, 255));
  r.run(14000, true);
  const size_t n = r.enc.sent.size();
  for (size_t i = n - 2; i < n; i++) TEST_ASSERT_EQUAL_HEX8(0x82, r.enc.type(i));
  TEST_ASSERT_FALSE(r.enc.sent[n - 1].second == state);
  r.run(2000, true);
  TEST_ASSERT_EQUAL(n + 1, r.enc.sent.size());
  // asleep: Off again
  r.drv.sleep(10);
  r.run(1000, true);
  const size_t s = r.enc.sent.size();
  TEST_ASSERT_EQUAL_HEX8(0x8C, r.enc.type(s - 1));
  r.run(16000, true);
  TEST_ASSERT_EQUAL(s + 1, r.enc.sent.size());
  TEST_ASSERT_EQUAL_HEX8(0x8C, r.enc.type(s));
  TEST_ASSERT_EQUAL(0, r.enc.byte8(s));
  // an effect: never
  Rig q;
  q.drv.tunables().keepAliveMs = 15000;
  FixtureValues v = fv(255, 0, 0, 0, 255);
  v.setFx(4, 0);
  q.drv.setFixture(10, v);
  q.run(1000, true);
  const size_t e = q.enc.sent.size();
  q.run(40000, true);
  TEST_ASSERT_EQUAL(e, q.enc.sent.size());
  // and off (0): no keep-alive
  Rig o;
  o.drv.setFixture(10, fv(255, 0, 0, 0, 255));
  o.run(1000, true);
  o.run(60000, true);
  TEST_ASSERT_EQUAL(4, o.enc.sent.size());
}

// O-19: a light whose sends were switched back on gets everything again, though nothing changed
static void test_resend_sends_it_all_again() {
  Rig r;
  r.drv.setFixture(10, fv(255, 0, 0, 0, 255));
  r.run(1000);
  TEST_ASSERT_EQUAL(4, r.enc.sent.size());
  const std::vector<uint8_t> state = r.enc.sent[3].second;
  r.drv.setFixture(10, fv(255, 0, 0, 0, 255));  // the same: nothing
  r.run(1000);
  TEST_ASSERT_EQUAL(4, r.enc.sent.size());
  r.drv.resend(10);
  r.run(1000);
  TEST_ASSERT_EQUAL(8, r.enc.sent.size());
  TEST_ASSERT_EQUAL_HEX8(0x8C, r.enc.type(4));
  TEST_ASSERT_EQUAL(1, r.enc.byte8(4));
  TEST_ASSERT_EQUAL_HEX8(0x82, r.enc.type(6));
  TEST_ASSERT_TRUE(r.enc.sent[7].second == state);
  // asleep: powered down again
  r.drv.sleep(10);
  r.run(1000);
  const size_t n = r.enc.sent.size();
  r.drv.resend(10);
  r.run(1000);
  TEST_ASSERT_EQUAL(n + 2, r.enc.sent.size());
  TEST_ASSERT_EQUAL_HEX8(0x8C, r.enc.type(n));
  TEST_ASSERT_EQUAL(0, r.enc.byte8(n));
  r.drv.resend(99);  // not one of its lights
  r.run(1000);
  TEST_ASSERT_EQUAL(n + 2, r.enc.sent.size());
}

static void test_scan_time_is_bounded() {
  TEST_ASSERT_EQUAL_UINT32(10000, sidusScanMs(false, 0));
  TEST_ASSERT_EQUAL_UINT32(5000, sidusScanMs(true, 5));
  TEST_ASSERT_EQUAL_UINT32(30000, sidusScanMs(true, 30));
  TEST_ASSERT_EQUAL_UINT32(30000, sidusScanMs(true, 31));
  TEST_ASSERT_EQUAL_UINT32(30000, sidusScanMs(true, 2000000));
  TEST_ASSERT_EQUAL_UINT32(1000, sidusScanMs(true, 0));
  TEST_ASSERT_EQUAL_UINT32(1000, sidusScanMs(true, -1));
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
  RUN_TEST(test_router_share_and_final_values);
  RUN_TEST(test_battery_poll);
  RUN_TEST(test_config_aputure_lights);
  RUN_TEST(test_openclapper_vectors);
  RUN_TEST(test_cct_above_10000);
  RUN_TEST(test_effects_match_reference_table);
  RUN_TEST(test_effect_settings);
  RUN_TEST(test_native_rgb);
  RUN_TEST(test_render_effect);
  RUN_TEST(test_driver_effect_then_white);
  RUN_TEST(test_driver_fire);
  RUN_TEST(test_fx_dmx_channel_and_config);
  RUN_TEST(test_driver_sleep);
  RUN_TEST(test_driver_copy_waits);
  RUN_TEST(test_battery);
  RUN_TEST(test_scan_time_is_bounded);
  RUN_TEST(test_keep_alive);
  RUN_TEST(test_resend_sends_it_all_again);
  RUN_TEST(test_air_handoff);
  RUN_TEST(test_air_handoff_given_up);
  RUN_TEST(test_sequence_numbers_run_out);
  RUN_TEST(test_fresh_sidus_address);
  RUN_TEST(test_a_restore_keeps_the_used_addresses);
  RUN_TEST(test_when_a_board_moves_address);
  RUN_TEST(test_router_failing_sidus_lets_bulbs_go);
  return UNITY_END();
}
