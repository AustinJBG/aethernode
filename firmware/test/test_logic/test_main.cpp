// Channel map, console parsing and throughput test runner.
#include <unity.h>

#include <cstring>

#include "../fakes.h"
#include "aether/brmesh_driver.h"
#include "aether/channel_map.h"
#include "aether/console.h"
#include "aether/light_tests.h"
#include "aether/loop_stage.h"
#include "aether/pairing.h"
#include "aether/throughput_test.h"

using namespace aether;

void setUp() {}
void tearDown() {}

static FixtureValues fv(uint8_t d, uint8_t r, uint8_t g, uint8_t b, uint8_t w = 0) {
  FixtureValues v;
  v.dim = d, v.r = r, v.g = g, v.b = b, v.w = w;
  return v;
}

void test_map_off_cases() {
  TEST_ASSERT_TRUE(mapBrMesh5ch(fv(0, 255, 255, 255, 255)) == LightCommand::off());
  TEST_ASSERT_TRUE(mapBrMesh5ch(fv(255, 0, 0, 0, 0)) == LightCommand::off());  // DMX-style: no colour = off
}

void test_map_color_and_brightness() {
  TEST_ASSERT_TRUE(mapBrMesh5ch(fv(255, 10, 20, 30)) == LightCommand::color(127, 10, 20, 30));
  TEST_ASSERT_EQUAL(1, dmxToFastconBrightness(1));
  TEST_ASSERT_EQUAL(64, dmxToFastconBrightness(128));
  TEST_ASSERT_EQUAL(127, dmxToFastconBrightness(255));
}

void test_map_white_mixes_into_colour() {
  // The bulbs drop colour + white-LED commands, so with a colour W is added through the RGB LEDs
  TEST_ASSERT_TRUE(mapBrMesh5ch(fv(255, 255, 0, 0, 0)) == LightCommand::color(127, 255, 0, 0));
  TEST_ASSERT_TRUE(mapBrMesh5ch(fv(255, 255, 0, 0, 255)) == LightCommand::color(127, 255, 128, 128));  // pink
  TEST_ASSERT_TRUE(mapBrMesh5ch(fv(255, 200, 0, 100, 128)) == LightCommand::color(127, 255, 100, 177));
  TEST_ASSERT_TRUE(mapBrMesh5ch(fv(255, 100, 0, 0, 50)) == LightCommand::color(127, 150, 50, 50));  // no clip, no scale
  // Colour added to a full white still changes it
  TEST_ASSERT_TRUE(mapBrMesh5ch(fv(255, 0, 0, 255, 255)) != mapBrMesh5ch(fv(255, 0, 0, 50, 255)));
  const LightCommand c = mapBrMesh5ch(fv(255, 255, 0, 0, 255));
  TEST_ASSERT_TRUE(c == LightCommand::color(c.brightness, c.r, c.g, c.b));  // never any white-LED bytes
}

void test_map_white_from_rgb() {
  const auto R = WhiteSource::Rgb;
  TEST_ASSERT_TRUE(mapBrMesh5ch(fv(255, 0, 0, 0, 255), R) == LightCommand::color(127, 255, 255, 255));
  TEST_ASSERT_TRUE(mapBrMesh5ch(fv(255, 0, 0, 0, 128), R) == LightCommand::color(127, 128, 128, 128));
  TEST_ASSERT_TRUE(mapBrMesh5ch(fv(255, 255, 0, 0, 0), R) == LightCommand::color(127, 255, 0, 0));
  TEST_ASSERT_TRUE(mapBrMesh5ch(fv(255, 200, 0, 100, 128), R) == LightCommand::color(127, 255, 100, 177));  // pastel
  TEST_ASSERT_TRUE(mapBrMesh5ch(fv(0, 0, 0, 0, 255), R) == LightCommand::off());
  // RGB white tint: W uses the light's own R, G, B for white
  const RgbWhite warmish{255, 200, 120};
  TEST_ASSERT_TRUE(mapBrMesh5ch(fv(255, 0, 0, 0, 255), R, warmish) == LightCommand::color(127, 255, 200, 120));
  TEST_ASSERT_TRUE(mapBrMesh5ch(fv(255, 0, 0, 0, 255), WhiteSource::Auto, warmish) == LightCommand::white(127));  // white alone: LEDs
  TEST_ASSERT_TRUE(mapBrMesh5ch(fv(255, 0, 0, 255, 255), WhiteSource::Auto, warmish) == LightCommand::color(127, 173, 136, 255));
  TEST_ASSERT_TRUE(mapBrMesh5ch(fv(255, 0, 0, 0, 255), R, RgbWhite{0, 0, 0}) == LightCommand::off());
}

void test_map_white_only() {
  TEST_ASSERT_TRUE(mapBrMesh5ch(fv(255, 0, 0, 0, 255)) == LightCommand::white(127));
  // dimmer x white
  TEST_ASSERT_TRUE(mapBrMesh5ch(fv(128, 0, 0, 0, 128)) == LightCommand::white(dmxToFastconBrightness(64)));
}

void test_parse_mesh_key() {
  uint8_t k[4];
  TEST_ASSERT_TRUE(parseMeshKey("0A1b2C3d", k));
  const uint8_t exp[4] = {0x0a, 0x1b, 0x2c, 0x3d};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(exp, k, 4);
  TEST_ASSERT_FALSE(parseMeshKey("0A1b2C3", k));
  TEST_ASSERT_FALSE(parseMeshKey("0A1b2C3g", k));
}

void test_parse_targets() {
  std::vector<uint8_t> all = {4, 5, 6}, out;
  TEST_ASSERT_TRUE(parseTargets("7", all, out));
  TEST_ASSERT_EQUAL(1, out.size());
  TEST_ASSERT_TRUE(parseTargets("1,2,255", all, out));
  TEST_ASSERT_EQUAL(3, out.size());
  TEST_ASSERT_EQUAL(255, out[2]);
  TEST_ASSERT_TRUE(parseTargets("all", all, out));
  TEST_ASSERT_TRUE(out == all);
  TEST_ASSERT_FALSE(parseTargets("0", all, out));
  TEST_ASSERT_FALSE(parseTargets("256", all, out));
  TEST_ASSERT_FALSE(parseTargets("1,", all, out));
  TEST_ASSERT_FALSE(parseTargets("x", all, out));
  TEST_ASSERT_FALSE(parseTargets("all", {}, out));
}

struct ConsoleRig {
  FakeClock clock;
  FakeAdvertiser adv;
  CaptureSink log;
  BrMeshDriver drv{adv, clock};
  ThroughputTest test{drv, clock, log};
  FakeScanner scanner;
  Pairing pairing{drv, scanner, clock, log};
  static uint32_t rnd() { return 7; }
  Console con{drv, test, pairing, log, adv, rnd};
  ConsoleRig() {
    adv.clock = &clock;
    drv.begin();
  }
  void run(uint32_t ms) {
    for (uint32_t i = 0; i < ms; i++) {
      pairing.tick();
      con.syncPairedLights();
      test.tick();
      drv.tick();
      clock.ms++;
    }
  }
};

void test_console_needs_key_and_never_prints_it() {
  ConsoleRig r;
  r.con.handleLine("on 1");
  TEST_ASSERT_TRUE(r.log.text.find("no mesh key") != std::string::npos);
  r.con.handleLine("key 1234abcd");
  r.con.handleLine("status");
  TEST_ASSERT_TRUE(r.log.text.find("1234abcd") == std::string::npos);
  TEST_ASSERT_TRUE(r.log.text.find("1234ABCD") == std::string::npos);
  r.con.handleLine("rgb 1,2 255 0 0");
  r.run(200);
  TEST_ASSERT_EQUAL(2, r.adv.started.size());
}

// The group experiment: 'gx try' sends one candidate layout, three copies through the raw queue
void test_console_group_experiment() {
  ConsoleRig r;
  r.con.handleLine("gx try 1");
  TEST_ASSERT_TRUE(r.log.text.find("no mesh key") != std::string::npos);
  r.con.handleLine("key 11223344");
  r.pairing.tunables().group = 1;
  r.con.handleLine("gx try 1");
  TEST_ASSERT_EQUAL(3, r.drv.rawQueueDepth());
  TEST_ASSERT_TRUE(r.log.text.find("kind=4 addr=1 sub=0 sent 3") != std::string::npos);
  r.con.handleLine("gx try 99");
  TEST_ASSERT_TRUE(r.log.text.find("no such candidate") != std::string::npos);
  r.con.handleLine("gx kind 16");
  TEST_ASSERT_TRUE(r.log.text.find("ERR bad value") != std::string::npos);
  r.con.handleLine("gx kind 2");
  r.con.handleLine("gx addr 255");
  r.con.handleLine("gx sub 1");
  TEST_ASSERT_TRUE(r.log.text.find("gx: kind=2 addr=255 sub=1") != std::string::npos);
  r.con.handleLine("gx addr group");
  r.con.handleLine("gx off");
  TEST_ASSERT_TRUE(r.log.text.find("kind=2 addr=1 sub=1 sent 3") != std::string::npos);
  r.run(2000);
  TEST_ASSERT_EQUAL(6, r.adv.started.size());  // every copy went on air
  TEST_ASSERT_EQUAL(0, r.drv.rawQueueDepth());
}

// "key" and "newkey" replace the key the paired bulbs answer to, and the board stores it at once:
// with lights paired they need the word confirm. (The help called both "RAM only".)
void test_console_key_in_use_needs_confirm() {
  ConsoleRig r;
  uint8_t was[4];
  auto key = [&](uint8_t out[4]) { memcpy(out, r.drv.encoder().meshKey(), 4); };
  auto same = [&] {
    uint8_t now[4];
    key(now);
    return memcmp(now, was, 4) == 0;
  };
  r.con.handleLine("key 1234abcd");  // no key yet: taken
  TEST_ASSERT_TRUE(r.drv.hasMeshKey());
  r.con.handleLine("key 0a0b0c0d");  // no lights paired: replaced freely
  key(was);
  TEST_ASSERT_EQUAL_HEX8(0x0a, was[0]);
  r.con.setLightIds({1, 2, 3});
  r.log.text.clear();
  r.con.handleLine("key 11223344");
  TEST_ASSERT_TRUE(same());
  TEST_ASSERT_TRUE(r.log.text.find("3 lights are paired") != std::string::npos);
  r.con.handleLine("newkey");
  TEST_ASSERT_TRUE(same());
  r.con.handleLine("key 11223344 yes");  // any other word is not the word
  TEST_ASSERT_TRUE(same());
  r.con.handleLine("key 11223344 confirm");
  TEST_ASSERT_FALSE(same());
  key(was);
  TEST_ASSERT_EQUAL_HEX8(0x11, was[0]);
  r.con.handleLine("newkey confirm");
  TEST_ASSERT_FALSE(same());
  // and the help no longer says the key stays in RAM
  r.log.text.clear();
  r.con.printHelp();
  TEST_ASSERT_TRUE(r.log.text.find("RAM only, never printed") == std::string::npos);
  TEST_ASSERT_TRUE(r.log.text.find("saved on the board") != std::string::npos);
}

void test_console_tune() {
  ConsoleRig r;
  r.con.handleLine("tune dur 35");
  r.con.handleLine("tune gap 2");
  r.con.handleLine("tune repeat 9");  // out of range
  TEST_ASSERT_EQUAL(35, r.drv.tunables().advDurationMs);
  TEST_ASSERT_EQUAL(2, r.drv.tunables().gapMs);
  TEST_ASSERT_EQUAL(1, r.drv.tunables().repeat);
  TEST_ASSERT_TRUE(r.log.text.find("ERR bad value") != std::string::npos);
}

// A-140: stopping the tests stops every one of them sending, not only the holds
void test_light_tests_stop_together() {
  using K = LightTests::Kind;
  LightTests t;
  uint32_t now = 1000;
  t.startMatch(1, now);
  t.startLed(2, now);
  int match = 0, led = 0;
  for (; now < 4000; now += 10)
    for (LightTests::Send s = t.due(now); s.kind != K::None; s = t.due(now)) (s.kind == K::Match ? match : led)++;
  TEST_ASSERT_EQUAL(2, match);  // white LEDs, then RGB white at 1.5 s
  TEST_ASSERT_EQUAL(3, led);    // step 1 twice, step 2 once so far
  TEST_ASSERT_EQUAL(2, t.stop(K::Led));  // (its light, for the caller to let go)
  TEST_ASSERT_TRUE(t.running(K::Match));
  t.stop(K::None);  // the page's Release, Flash's Stop
  for (uint32_t end = now + 3000; now < end; now += 10) TEST_ASSERT_TRUE(t.due(now).kind == K::None);
  TEST_ASSERT_FALSE(t.running(K::None));
  // a test starting on a light ends the others on it; Flash stopped on a light ends its tests
  t.startMatch(3, now);
  t.startRaw(3, now);
  t.stopOn(3, K::Raw);
  TEST_ASSERT_FALSE(t.running(K::Match));
  TEST_ASSERT_TRUE(t.running(K::Raw));
  t.stopOn(3);
  TEST_ASSERT_FALSE(t.running(K::Raw));
  // the LED test runs its 8 steps of 2 s, each sent twice, then stops by itself
  LightTests l;
  l.startLed(4, 0);
  int sends = 0;
  for (uint32_t m = 0; m < 20000; m += 10)
    for (LightTests::Send s = l.due(m); s.kind != K::None; s = l.due(m)) sends++, TEST_ASSERT_EQUAL(4, s.light);
  TEST_ASSERT_EQUAL(16, sends);
  TEST_ASSERT_EQUAL(-1, l.ledStep());
}

// A-141: a deadline is never 0 (none), even over the clock's wrap; the command tester's hold is
// let go once it passes, so it doesn't read as on again 25 days later
void test_deadlines() {
  const uint32_t at = 0xFFFFFFFFu - 1499;
  const uint32_t d = armDeadline(at, 1500);
  TEST_ASSERT_TRUE(d != 0);
  TEST_ASSERT_FALSE(deadlinePassed(d, at + 1499));
  TEST_ASSERT_TRUE(deadlinePassed(d, at + 1501));
  TEST_ASSERT_FALSE(deadlinePassed(0, 12345));  // none never comes
  TEST_ASSERT_TRUE(armDeadline(5, 0) == 5);
  using K = LightTests::Kind;
  LightTests t;
  t.startRaw(1, 1000);
  TEST_ASSERT_TRUE(t.due(1000).kind == K::None);  // after the hold's own white
  TEST_ASSERT_TRUE(t.due(1000 + LightTests::kAfterHoldMs).kind == K::Raw);
  t.startRaw(1, 2000);  // held already: at once
  TEST_ASSERT_TRUE(t.due(2000).kind == K::Raw);
  for (uint32_t m = 2000; m < 2000 + LightTests::kRawHoldMs + 1000; m += 500) t.due(m);
  TEST_ASSERT_FALSE(t.running(K::Raw));
  const uint32_t later = 2000 + 25u * 86400000u;
  t.startRaw(1, later);
  TEST_ASSERT_TRUE(t.due(later).kind == K::None);  // a new hold: it waits for the hold's white
  TEST_ASSERT_TRUE(t.due(later + LightTests::kAfterHoldMs).kind == K::Raw);
}

void test_burst_runs_and_reports() {
  ConsoleRig r;
  r.con.handleLine("key 11223344");
  r.con.handleLine("lights 1,2,3");
  r.con.handleLine("burst all 4");
  TEST_ASSERT_TRUE(r.test.running());
  r.run(2000);
  TEST_ASSERT_FALSE(r.test.running());
  TEST_ASSERT_EQUAL(12, r.adv.started.size());  // 3 lights x 4 rounds
  TEST_ASSERT_TRUE(r.log.text.find("RESULT,burst,lights=3,offered=12,values=12,sends=12") != std::string::npos);
  // every light ends on the check colour
  LightCommand last;
  for (uint8_t id : {1, 2, 3}) {
    TEST_ASSERT_TRUE(r.drv.lastSent(id, last));
    TEST_ASSERT_TRUE(last == LightCommand::color(127, 0, 255, 0));
  }
}

void test_ramp_drops_stale_values() {
  ConsoleRig r;
  r.con.handleLine("key 11223344");
  r.con.handleLine("ramp 1,2,3,4,5 1000 30");  // 5 lights x 30 Hz = 150 values/s offered
  r.run(3000);
  TEST_ASSERT_FALSE(r.test.running());
  const DriverStatus st = r.drv.status();
  TEST_ASSERT_TRUE(st.superseded > 0);  // 60 ms per send can't keep up
  LightCommand last;
  for (uint8_t id : {1, 2, 3, 4, 5}) {
    TEST_ASSERT_TRUE(r.drv.lastSent(id, last));
    TEST_ASSERT_TRUE(last == LightCommand::on(127));  // final value always lands
  }
}

void test_sweep_restores_tunables() {
  ConsoleRig r;
  r.con.handleLine("key 11223344");
  r.drv.tunables().advDurationMs = 77;
  r.con.handleLine("sweep 1 2 100");
  r.run(20000);
  TEST_ASSERT_FALSE(r.test.running());
  TEST_ASSERT_EQUAL(77, r.drv.tunables().advDurationMs);
  size_t results = 0, pos = 0;
  while ((pos = r.log.text.find("RESULT,burst", pos)) != std::string::npos) results++, pos++;
  TEST_ASSERT_EQUAL(ThroughputTest::defaultGrid().size(), results);
}

// A-43: a stuck report names the part of the loop it stopped in, and the request it was answering
static void test_stuck_report_names_the_stage() {
  char b[96];
  loop_stage::describe(b, sizeof b, loop_stage::Web, "POST /api/show");
  TEST_ASSERT_EQUAL_STRING("It was in the web server (POST /api/show)", b);
  loop_stage::describe(b, sizeof b, loop_stage::Cluster, "");
  TEST_ASSERT_EQUAL_STRING("It was in the cluster link", b);
  loop_stage::describe(b, sizeof b, loop_stage::Aputure, nullptr);
  TEST_ASSERT_EQUAL_STRING("It was in the Aputure radio", b);
  loop_stage::describe(b, sizeof b, loop_stage::None, "GET /");
  TEST_ASSERT_EQUAL_STRING("Where in the loop isn't known", b);
  loop_stage::describe(b, sizeof b, 200, nullptr);  // (kept memory from another firmware)
  TEST_ASSERT_EQUAL_STRING("Where in the loop isn't known", b);
  for (uint8_t s = 1; s < loop_stage::Count; s++) TEST_ASSERT_TRUE(loop_stage::name(s)[0] != 0);
  char small[12];
  loop_stage::describe(small, sizeof small, loop_stage::Web, "POST /api/show");  // cut, still ended
  TEST_ASSERT_EQUAL(11, strlen(small));
}

// T-15: the loop watchdog's sums. A beat made after the watchdog read the time is not "stuck" (it
// was 4294967 s and restarted a node mid-show); 19,999 ms quiet is fine and 20,000 is not, across
// the 49.7-day wrap too
static void test_watchdog_arithmetic() {
  using namespace loop_stage;
  TEST_ASSERT_FALSE(stuck(1000, 1005, 20000));
  TEST_ASSERT_EQUAL_INT32(-5, quietMs(1000, 1005));
  TEST_ASSERT_FALSE(stuck(20999, 1000, 20000));
  TEST_ASSERT_TRUE(stuck(21000, 1000, 20000));
  TEST_ASSERT_EQUAL_INT32(19, quietMs(3, 0xFFFFFFF0u));
  TEST_ASSERT_FALSE(stuck(3, 0xFFFFFFF0u, 20000));
  TEST_ASSERT_TRUE(stuck(19984, 0xFFFFFFF0u, 20000));
  TEST_ASSERT_FALSE(stuck(0xFFFFFFF0u, 3, 20000));  // a beat just after the wrap, read before it
  // the out-of-memory window
  TEST_ASSERT_TRUE(failedJustBefore(100, 95));
  TEST_ASSERT_FALSE(failedJustBefore(100, 94));
  TEST_ASSERT_FALSE(failedJustBefore(5, 100));  // stamped after the crash: not this crash's
  char b[24];
  duration(b, sizeof b, 119);
  TEST_ASSERT_EQUAL_STRING("119 s", b);
  duration(b, sizeof b, 900);
  TEST_ASSERT_EQUAL_STRING("15 min", b);
  duration(b, sizeof b, 3 * 3600 + 7 * 60 + 5);
  TEST_ASSERT_EQUAL_STRING("3 h 7 min", b);
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_watchdog_arithmetic);
  RUN_TEST(test_stuck_report_names_the_stage);
  RUN_TEST(test_map_off_cases);
  RUN_TEST(test_map_color_and_brightness);
  RUN_TEST(test_map_white_only);
  RUN_TEST(test_map_white_mixes_into_colour);
  RUN_TEST(test_map_white_from_rgb);
  RUN_TEST(test_parse_mesh_key);
  RUN_TEST(test_parse_targets);
  RUN_TEST(test_console_needs_key_and_never_prints_it);
  RUN_TEST(test_console_key_in_use_needs_confirm);
  RUN_TEST(test_console_tune);
  RUN_TEST(test_console_group_experiment);
  RUN_TEST(test_burst_runs_and_reports);
  RUN_TEST(test_ramp_drops_stale_values);
  RUN_TEST(test_sweep_restores_tunables);
  RUN_TEST(test_light_tests_stop_together);
  RUN_TEST(test_deadlines);
  return UNITY_END();
}
