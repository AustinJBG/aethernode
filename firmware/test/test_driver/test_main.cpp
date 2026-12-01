// BR Mesh driver scheduler tests: timing state machine, newest-wins, change-only, round-robin
// fairness, per-light minimum interval and repeats.
#include <unity.h>

#include "../fakes.h"
#include "aether/brmesh_driver.h"
#include "aether/channel_map.h"
#include "aether/fastcon_codec.h"

using namespace aether;

static const uint8_t KEY[4] = {0xaa, 0xbb, 0xcc, 0xdd};

struct Rig {
  FakeClock clock;
  FakeAdvertiser adv;
  BrMeshDriver drv{adv, clock};
  Rig() {
    adv.clock = &clock;
    drv.begin();
    drv.setMeshKey(KEY);
    drv.tunables().advDurationMs = 50;
    drv.tunables().gapMs = 10;
  }
  // Advance time 1 ms at a time, ticking the driver
  void run(uint32_t ms) {
    for (uint32_t i = 0; i < ms; i++) {
      drv.tick();
      clock.ms++;
    }
  }
};

// Records which light each transmission was for: the watched light whose pending flag cleared.
struct OrderRig : Rig {
  std::vector<uint8_t> order;
  void runTracking(uint32_t ms, const std::vector<uint8_t> &watch) {
    for (uint32_t i = 0; i < ms; i++) {
      const size_t before = adv.started.size();
      std::vector<bool> pendingBefore(256);
      for (uint8_t id : watch) pendingBefore[id] = drv.isPending(id);
      drv.tick();
      if (adv.started.size() > before) {
        // whichever watched light stopped being pending, or is the only candidate, was sent
        for (uint8_t id : watch)
          if (pendingBefore[id] && !drv.isPending(id)) order.push_back(id);
      }
      clock.ms++;
    }
  }
};

void setUp() {}
void tearDown() {}

void test_send_timing_burst_and_gap() {
  Rig r;
  r.drv.send(1, LightCommand::on(127), true);
  r.drv.send(2, LightCommand::on(127), true);
  r.run(200);
  TEST_ASSERT_EQUAL(2, r.adv.started.size());
  // second command starts after duration + gap
  TEST_ASSERT_EQUAL_UINT32(60, r.adv.started[1].at - r.adv.started[0].at);
  TEST_ASSERT_EQUAL(31, r.adv.started[0].data.size());
  TEST_ASSERT_EQUAL(2, r.adv.stops);
  TEST_ASSERT_TRUE(r.drv.idle());
}

void test_adv_params_passed() {
  Rig r;
  r.drv.tunables().advIntervalMin = 0x20;
  r.drv.tunables().advIntervalMax = 0x10;  // below min -> raised to min
  r.drv.send(1, LightCommand::on(10), true);
  r.run(1);
  TEST_ASSERT_EQUAL_HEX16(0x20, r.adv.started[0].params.intervalMin);
  TEST_ASSERT_EQUAL_HEX16(0x20, r.adv.started[0].params.intervalMax);
}

void test_newest_wins() {
  Rig r;
  r.drv.send(1, LightCommand::on(10), true);
  r.run(1);  // light 1 on air
  r.drv.send(2, LightCommand::on(10), true);
  r.drv.send(2, LightCommand::on(20), true);
  r.drv.send(2, LightCommand::on(30), true);
  r.run(200);
  TEST_ASSERT_EQUAL(2, r.adv.started.size());
  LightCommand last;
  TEST_ASSERT_TRUE(r.drv.lastSent(2, last));
  TEST_ASSERT_TRUE(last == LightCommand::on(30));
  TEST_ASSERT_EQUAL_UINT32(2, r.drv.status().superseded);
}

void test_change_only_skips_unchanged() {
  Rig r;
  FixtureValues v;
  v.dim = 255, v.r = 255;
  r.drv.setFixture(5, v);
  r.run(100);
  r.drv.setFixture(5, v);  // same again: skipped
  r.run(100);
  TEST_ASSERT_EQUAL(1, r.adv.started.size());
  TEST_ASSERT_EQUAL_UINT32(1, r.drv.status().skippedUnchanged);
  v.g = 10;
  r.drv.setFixture(5, v);
  r.run(100);
  TEST_ASSERT_EQUAL(2, r.adv.started.size());
}

void test_revert_while_pending_is_sent() {
  Rig r;
  FixtureValues a, b;
  a.dim = 255, a.r = 255;
  b.dim = 255, b.b = 255;
  r.drv.setFixture(9, a);
  r.run(100);  // a sent
  r.drv.send(1, LightCommand::on(1), true);
  r.run(1);  // light 1 on air, light 9 must wait
  r.drv.setFixture(9, b);
  r.drv.setFixture(9, a);  // back to what was last sent, but b is pending: must replace it
  r.run(200);
  LightCommand last;
  r.drv.lastSent(9, last);
  TEST_ASSERT_TRUE(last == mapBrMesh5ch(a));
}

void test_round_robin_fairness() {
  OrderRig r;
  // A busy light keeps changing; two others change once. They must not be starved.
  r.drv.send(1, LightCommand::on(1), true);
  r.drv.send(2, LightCommand::on(1), true);
  r.drv.send(3, LightCommand::on(1), true);
  for (int i = 0; i < 5; i++) {
    r.runTracking(60, {1, 2, 3});
    r.drv.send(1, LightCommand::on(static_cast<uint8_t>(10 + i)), true);
  }
  r.runTracking(300, {1, 2, 3});
  TEST_ASSERT_TRUE(r.order.size() >= 3);
  TEST_ASSERT_EQUAL(1, r.order[0]);
  TEST_ASSERT_EQUAL(2, r.order[1]);
  TEST_ASSERT_EQUAL(3, r.order[2]);
}

void test_per_light_min_interval() {
  Rig r;
  r.drv.tunables().perLightMinIntervalMs = 500;
  r.drv.send(1, LightCommand::on(1), true);
  r.run(100);
  r.drv.send(1, LightCommand::on(2), true);
  r.run(300);  // t=400 since first send: still blocked
  TEST_ASSERT_EQUAL(1, r.adv.started.size());
  r.run(200);
  TEST_ASSERT_EQUAL(2, r.adv.started.size());
}

void test_min_interval_lets_others_through() {
  Rig r;
  r.drv.tunables().perLightMinIntervalMs = 1000;
  r.drv.send(1, LightCommand::on(1), true);
  r.run(100);
  r.drv.send(1, LightCommand::on(2), true);  // blocked by min interval
  r.drv.send(2, LightCommand::on(2), true);  // queued behind it, but eligible
  r.run(100);
  TEST_ASSERT_EQUAL(2, r.adv.started.size());
  TEST_ASSERT_TRUE(r.drv.isPending(1));
  TEST_ASSERT_FALSE(r.drv.isPending(2));
}

void test_repeat_interleaves_and_reuses_packet() {
  Rig r;
  r.drv.tunables().repeat = 2;
  r.drv.send(1, LightCommand::on(1), true);
  r.drv.send(2, LightCommand::on(1), true);
  r.run(400);
  TEST_ASSERT_EQUAL(4, r.adv.started.size());
  // order 1,2,1,2 and each repeat is byte-identical (same sequence number)
  TEST_ASSERT_TRUE(r.adv.started[0].data == r.adv.started[2].data);
  TEST_ASSERT_TRUE(r.adv.started[1].data == r.adv.started[3].data);
  TEST_ASSERT_FALSE(r.adv.started[0].data == r.adv.started[1].data);
  TEST_ASSERT_EQUAL_UINT32(4, r.drv.status().sends);
  TEST_ASSERT_EQUAL_UINT32(2, r.drv.status().valuesSent);
}

void test_no_key_drops_with_error() {
  FakeClock clock;
  FakeAdvertiser adv;
  BrMeshDriver drv(adv, clock);
  drv.begin();
  drv.send(1, LightCommand::on(1), true);
  drv.tick();
  TEST_ASSERT_EQUAL(0, adv.started.size());
  TEST_ASSERT_EQUAL_UINT32(1, drv.status().errors);
  TEST_ASSERT_TRUE(drv.idle());
}

void test_start_failure_retries() {
  Rig r;
  r.adv.failNext = true;
  r.drv.send(1, LightCommand::on(1), true);
  r.run(100);
  TEST_ASSERT_EQUAL(1, r.adv.started.size());
  TEST_ASSERT_EQUAL_UINT32(1, r.drv.status().errors);
}

void test_latency_stats() {
  Rig r;
  r.drv.send(1, LightCommand::on(1), true);
  r.drv.send(2, LightCommand::on(1), true);
  r.drv.send(3, LightCommand::on(1), true);
  r.run(300);
  const DriverStatus st = r.drv.status();
  TEST_ASSERT_EQUAL_UINT32(0, st.latencyMinMs);
  TEST_ASSERT_EQUAL_UINT32(120, st.latencyMaxMs);
  TEST_ASSERT_EQUAL_UINT32(60, st.latencyAvgMs);
  TEST_ASSERT_EQUAL_UINT32(3, st.maxQueueDepth);
}

void test_refresh_resends_settled_value() {
  Rig r;
  r.drv.tunables().refresh1Ms = 120;
  r.drv.tunables().refresh2Ms = 1000;
  r.drv.send(1, LightCommand::on(127), false);
  r.run(100);
  TEST_ASSERT_EQUAL(1, r.adv.started.size());
  r.run(200);  // first refresh 120 ms after the send
  TEST_ASSERT_EQUAL(2, r.adv.started.size());
  r.run(1100);  // second refresh 1 s after that
  TEST_ASSERT_EQUAL(3, r.adv.started.size());
  r.run(3000);  // and no more
  TEST_ASSERT_EQUAL(3, r.adv.started.size());
  TEST_ASSERT_EQUAL(2, r.drv.refreshes());
  TEST_ASSERT_EQUAL(1, r.drv.status().valuesSent);
  r.drv.send(1, LightCommand::off(), false);  // a new value goes out at once
  r.run(10);
  TEST_ASSERT_EQUAL(4, r.adv.started.size());
}

void test_refresh_waits_for_new_values() {
  Rig r;
  r.drv.tunables().refresh1Ms = 1;
  r.drv.send(1, LightCommand::on(127), false);
  r.run(1);
  for (uint8_t id = 2; id <= 4; id++) r.drv.send(id, LightCommand::on(127), false);
  r.run(180);  // lights 2-4 go first; light 1's refresh only after them
  TEST_ASSERT_EQUAL(4, r.adv.started.size());
  TEST_ASSERT_EQUAL(0, r.drv.refreshes());
  r.run(60);
  TEST_ASSERT_EQUAL(1, r.drv.refreshes());
}

// Light 1 keeps changing (an effect); light 2 was set once, to black say, and its bulb missed it.
// Its refreshes used to wait for as long as light 1 kept moving. Now each goes out once it is
// 300 ms overdue, in one slot of every four.
void test_refresh_goes_out_while_another_light_keeps_changing() {
  Rig r;
  r.drv.tunables().refresh1Ms = 120;
  r.drv.tunables().refresh2Ms = 1000;
  r.drv.send(2, LightCommand::on(0), false);
  for (int t = 0; t < 3000; t += 10) {
    r.drv.send(1, LightCommand::on(static_cast<uint8_t>(1 + (t / 10) % 120)), false);
    r.run(10);
  }
  TEST_ASSERT_EQUAL(2, r.drv.refreshes());      // both of light 2's, though light 1 never stopped
  TEST_ASSERT_TRUE(r.adv.started.size() >= 45);  // and light 1 kept nearly every slot (50 in 3 s)
  LightCommand last;
  TEST_ASSERT_TRUE(r.drv.lastSent(2, last));
}

// A cue to twelve lights: the first light's refresh is long overdue before the last has had its
// value, and still waits. A refresh only passes lights that have been sent to since it came due.
void test_refresh_never_passes_a_value_not_yet_sent() {
  Rig r;
  r.drv.tunables().refresh1Ms = 1;
  r.drv.send(1, LightCommand::on(127), false);
  r.run(1);
  for (uint8_t id = 2; id <= 13; id++) r.drv.send(id, LightCommand::on(127), false);
  r.run(720);  // one slot each, 60 ms apart: light 13 goes at 720 ms
  TEST_ASSERT_EQUAL(13, r.adv.started.size());
  TEST_ASSERT_EQUAL(0, r.drv.refreshes());
  r.run(60);
  TEST_ASSERT_EQUAL(1, r.drv.refreshes());
}

// Refreshes still give way to new values: one sending slot in four at most, however many are
// overdue. (Twelve lights settle here, so 24 refreshes are wanted and the slots can't take them
// all: with four lights the old version of this test passed with the limit removed.)
void test_refresh_takes_one_slot_in_four_at_most() {
  Rig r;
  r.drv.tunables().refresh1Ms = 1;
  r.drv.tunables().refresh2Ms = 1;
  for (uint8_t id = 10; id <= 21; id++) r.drv.send(id, LightCommand::on(50), false);
  r.run(2400);  // all twelve sent and (nothing else waiting) refreshed twice
  TEST_ASSERT_EQUAL(24, r.drv.refreshes());
  const uint32_t before = r.drv.refreshes();
  const size_t startsBefore = r.adv.started.size();
  // now light 1 changes without a pause while the twelve settle again
  for (uint8_t id = 10; id <= 21; id++) r.drv.send(id, LightCommand::on(60), false);
  for (int t = 0; t < 2400; t += 10) {
    r.drv.send(1, LightCommand::on(static_cast<uint8_t>(1 + (t / 10) % 120)), false);
    r.run(10);
  }
  const uint32_t refreshed = r.drv.refreshes() - before;
  const size_t starts = r.adv.started.size() - startsBefore;
  TEST_ASSERT_TRUE(refreshed >= 4);           // the settled lights do get refreshed
  TEST_ASSERT_TRUE(refreshed * 4 <= starts);  // in no more than a quarter of the slots
  TEST_ASSERT_TRUE(refreshed < 24);           // (more were wanted than the limit lets through)
}

// A late refresh also waits for lights that have been sent before but not since it came due: a
// second value on its way to twelve lights isn't held up by another light's repeat.
void test_refresh_waits_for_values_sent_before_but_not_since() {
  Rig r;
  r.drv.tunables().refresh1Ms = 1;
  for (uint8_t id = 10; id <= 21; id++) r.drv.send(id, LightCommand::on(50), false);
  r.drv.send(2, LightCommand::on(50), false);
  r.run(1700);  // thirteen lights sent and refreshed once: all settled
  const uint32_t base = r.drv.refreshes();
  TEST_ASSERT_EQUAL(13, base);
  r.drv.send(1, LightCommand::on(100), false);  // light 1: sent first, its refresh due at once
  for (uint8_t id = 10; id <= 21; id++) r.drv.send(id, LightCommand::on(60), false);  // then a second value for the twelve
  for (int t = 0; t < 730; t += 10) {  // light 2 keeps changing all the while
    r.drv.send(2, LightCommand::on(static_cast<uint8_t>(1 + (t / 10) % 100)), false);
    r.run(10);
  }
  // the twelfth has only just gone out: nothing was refreshed ahead of the twelve, though light
  // 1's refresh (and the first of theirs) has been more than 300 ms overdue for a while
  TEST_ASSERT_EQUAL(base, r.drv.refreshes());
  for (int t = 730; t < 930; t += 10) {
    r.drv.send(2, LightCommand::on(static_cast<uint8_t>(1 + (t / 10) % 100)), false);
    r.run(10);
  }
  TEST_ASSERT_EQUAL(base + 1, r.drv.refreshes());  // and now one is
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_send_timing_burst_and_gap);
  RUN_TEST(test_adv_params_passed);
  RUN_TEST(test_newest_wins);
  RUN_TEST(test_change_only_skips_unchanged);
  RUN_TEST(test_revert_while_pending_is_sent);
  RUN_TEST(test_round_robin_fairness);
  RUN_TEST(test_per_light_min_interval);
  RUN_TEST(test_min_interval_lets_others_through);
  RUN_TEST(test_repeat_interleaves_and_reuses_packet);
  RUN_TEST(test_no_key_drops_with_error);
  RUN_TEST(test_start_failure_retries);
  RUN_TEST(test_latency_stats);
  RUN_TEST(test_refresh_resends_settled_value);
  RUN_TEST(test_refresh_waits_for_new_values);
  RUN_TEST(test_refresh_goes_out_while_another_light_keeps_changing);
  RUN_TEST(test_refresh_never_passes_a_value_not_yet_sent);
  RUN_TEST(test_refresh_takes_one_slot_in_four_at_most);
  RUN_TEST(test_refresh_waits_for_values_sent_before_but_not_since);
  return UNITY_END();
}
