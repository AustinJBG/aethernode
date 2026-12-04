// BR Mesh driver scheduler tests: timing state machine, newest-wins, change-only, round-robin
// fairness, per-light minimum interval and repeats.
#include <unity.h>

#include <string>

#include "../fakes.h"
#include "aether/brmesh_driver.h"
#include "aether/channel_map.h"
#include "aether/fastcon_codec.h"
#include "aether/ring.h"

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

// The advertisement for this light and value with this sequence number
static std::vector<uint8_t> expectedAdv(uint8_t id, const LightCommand &cmd, uint8_t seq) {
  fastcon::Encoder e;
  e.setMeshKey(KEY);
  e.setSequence(seq);
  uint8_t payload[fastcon::kPayloadSize];
  const size_t n = e.encodeSingle(id, cmd, payload);
  uint8_t adv[fastcon::kMaxAdvSize];
  const size_t len = fastcon::Encoder::buildAdv(payload, n, adv);
  return std::vector<uint8_t>(adv, adv + len);
}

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

// 0.33.2: a settled value goes out three more times (0.12 s, 1 s and 3 s after each send), and
// every copy has a sequence number of its own. They were byte-for-byte copies of the first send,
// so a bulb that had dropped it (it looks as if as a duplicate sequence number) dropped every
// copy too, and caught up only at the 12 s keep-alive: in a fade, one bulb 12-15 s behind.
static void test_refreshes_have_fresh_sequence_numbers() {
  Rig r;
  r.drv.tunables().refresh1Ms = 120;
  r.drv.tunables().refresh2Ms = 1000;
  r.drv.tunables().refresh3Ms = 3000;
  r.drv.send(1, LightCommand::on(90), false);
  r.run(100);
  TEST_ASSERT_EQUAL(1, r.adv.started.size());
  r.run(4500);
  TEST_ASSERT_EQUAL(4, r.adv.started.size());
  TEST_ASSERT_EQUAL(3, r.drv.refreshes());
  TEST_ASSERT_UINT32_WITHIN(5, 120, r.adv.started[1].at - r.adv.started[0].at);
  TEST_ASSERT_UINT32_WITHIN(5, 1000, r.adv.started[2].at - r.adv.started[1].at);
  TEST_ASSERT_UINT32_WITHIN(5, 3000, r.adv.started[3].at - r.adv.started[2].at);
  for (size_t i = 0; i < r.adv.started.size(); i++)
    TEST_ASSERT_TRUE(r.adv.started[i].data == expectedAdv(1, LightCommand::on(90), static_cast<uint8_t>(i)));
  r.run(10000);  // and no more
  TEST_ASSERT_EQUAL(4, r.adv.started.size());
  TEST_ASSERT_EQUAL(1, r.drv.status().valuesSent);
}

// A value that changes before its refreshes are done starts them over, at the first
static void test_a_new_value_starts_the_refreshes_over() {
  Rig r;
  r.drv.tunables().refresh1Ms = 120;
  r.drv.tunables().refresh2Ms = 1000;
  r.drv.tunables().refresh3Ms = 3000;
  r.drv.send(1, LightCommand::on(90), false);
  r.run(1500);  // the send and two refreshes
  TEST_ASSERT_EQUAL(3, r.adv.started.size());
  r.drv.send(1, LightCommand::on(40), false);
  r.run(5000);
  TEST_ASSERT_EQUAL(7, r.adv.started.size());  // the new value and its three
  TEST_ASSERT_UINT32_WITHIN(5, 120, r.adv.started[4].at - r.adv.started[3].at);
  TEST_ASSERT_TRUE(r.adv.started[6].data == expectedAdv(1, LightCommand::on(40), 6));
}

// A-107: a held look's value goes out again every keepAliveMs (a bulb power-cycled mid-look comes
// back to it), and its two refreshes aren't started over by it
static void test_keep_alive_resends_a_held_value() {
  Rig r;
  r.drv.tunables().refresh1Ms = 120;
  r.drv.tunables().refresh2Ms = 1000;
  r.drv.tunables().keepAliveMs = 12000;
  r.drv.send(1, LightCommand::on(127), false);
  r.run(60000);
  TEST_ASSERT_EQUAL(2, r.drv.refreshes());
  TEST_ASSERT_EQUAL(4, r.drv.keepAlives());  // 13.1, 25.1, 37.1 and 49.1 s
  TEST_ASSERT_EQUAL(7, r.adv.started.size());
  for (size_t i = 1; i < r.adv.started.size(); i++) {
    TEST_ASSERT_TRUE(r.adv.started[i].at - r.adv.started[i - 1].at <= 12100);
    // the same value, each time with a new sequence number (0.33.2)
    TEST_ASSERT_TRUE(r.adv.started[i].data == expectedAdv(1, LightCommand::on(127), static_cast<uint8_t>(i)));
  }
  r.drv.tunables().keepAliveMs = 0;  // off
  r.run(30000);
  TEST_ASSERT_EQUAL(7, r.adv.started.size());
}

// ... and never ahead of a new value, or while the router says an Aputure message is waiting
static void test_keep_alive_waits_its_turn() {
  Rig r;
  r.drv.tunables().keepAliveMs = 1000;
  r.drv.send(1, LightCommand::on(127), false);
  r.run(1000);  // light 1's keep-alive is due now
  r.drv.send(2, LightCommand::on(50), false);
  r.run(1);
  TEST_ASSERT_EQUAL(2, r.adv.started.size());
  const std::vector<uint8_t> one = r.adv.started[0].data;
  TEST_ASSERT_FALSE(r.adv.started[1].data == one);  // the new value first
  r.run(100);
  TEST_ASSERT_EQUAL(3, r.adv.started.size());
  // then the keep-alive: light 1's value, with a sequence number of its own (0.33.2)
  TEST_ASSERT_TRUE(r.adv.started[2].data == expectedAdv(1, LightCommand::on(127), 2));
  r.drv.setKeepAliveOk(false);
  const size_t n = r.adv.started.size();
  r.run(5000);
  TEST_ASSERT_EQUAL(n, r.adv.started.size());
  r.drv.setKeepAliveOk(true);
  r.run(100);
  TEST_ASSERT_TRUE(r.adv.started.size() > n);
}

// A-108: a radio that refuses every start: tried after a gap that doubles up to 1 s (it was
// every 10 ms, each try holding the loop in the controller's timeouts), and the value goes once it
// takes it
static void test_refused_starts_back_off() {
  Rig r;
  r.adv.failUntil = r.clock.ms + 5000;
  r.drv.send(1, LightCommand::on(1), true);
  r.run(5000);
  TEST_ASSERT_TRUE(r.adv.attempts >= 8);
  TEST_ASSERT_TRUE(r.adv.attempts <= 12);
  TEST_ASSERT_EQUAL(0, r.adv.started.size());
  TEST_ASSERT_TRUE(r.drv.failingForMs() >= 4000);
  r.run(1100);
  TEST_ASSERT_EQUAL(1, r.adv.started.size());
  TEST_ASSERT_EQUAL(0, r.drv.failingForMs());
  r.drv.send(1, LightCommand::on(2), true);  // and back to the usual gap at once
  r.run(70);
  TEST_ASSERT_EQUAL(2, r.adv.started.size());
}

// A-147: values dropped from the queue are owed: clearQueue() counts up cleared(), and the next
// value for each light goes out even if it's the one sent before
static void test_clear_queue_owes_the_values() {
  Rig r;
  r.drv.send(1, LightCommand::on(10), false);
  r.run(100);
  r.drv.send(2, LightCommand::on(20), false);
  const uint32_t c = r.drv.cleared();
  r.drv.clearQueue();
  TEST_ASSERT_EQUAL(c + 1, r.drv.cleared());
  r.run(100);
  TEST_ASSERT_EQUAL(1, r.adv.started.size());  // light 2's went nowhere
  r.drv.send(1, LightCommand::on(10), false);  // (what NodeCore does: every value again)
  r.drv.send(2, LightCommand::on(20), false);
  r.run(200);
  TEST_ASSERT_EQUAL(3, r.adv.started.size());
  // resend(): the next value goes though it's the same
  r.drv.send(1, LightCommand::on(10), false);
  r.run(100);
  TEST_ASSERT_EQUAL(3, r.adv.started.size());
  r.drv.resend(1);
  r.drv.send(1, LightCommand::on(10), false);
  r.run(100);
  TEST_ASSERT_EQUAL(4, r.adv.started.size());
}

// O-09: the send queues are fixed rings (no heap): order kept round the wrap, the front taken
// back, a full ring refuses, and a removal from the middle keeps the rest in order
static void test_ring() {
  Ring<int, 4> q;
  for (int round = 0; round < 1000; round++) {  // the head goes round 250 times
    TEST_ASSERT_TRUE(q.push_back(round));
    TEST_ASSERT_TRUE(q.push_back(round + 1));
    TEST_ASSERT_EQUAL(round, q.front());
    q.pop_front();
    TEST_ASSERT_EQUAL(round + 1, q.front());
    q.pop_front();
    TEST_ASSERT_TRUE(q.empty());
  }
  q.push_back(1), q.push_back(2), q.push_front(0), q.push_back(3);
  TEST_ASSERT_TRUE(q.full());
  TEST_ASSERT_FALSE(q.push_back(9));
  TEST_ASSERT_FALSE(q.push_front(9));
  TEST_ASSERT_EQUAL(0, q[0]);
  TEST_ASSERT_EQUAL(3, q[3]);
  q.eraseAt(1);
  int want[] = {0, 2, 3}, k = 0;
  for (int v : q) TEST_ASSERT_EQUAL(want[k++], v);
  TEST_ASSERT_EQUAL(3, k);
  q.eraseAt(7);  // past the end: nothing
  TEST_ASSERT_EQUAL(3, q.size());
  q.clear();
  TEST_ASSERT_TRUE(q.empty());
}

// O-09: more than a thousand sends through the light queue (its ring wraps several times), then a
// start the radio refuses: that light goes again first, ahead of the others
static void test_queue_wraps_and_retries_at_front() {
  OrderRig r;
  for (int round = 0; round < 400; round++) {
    for (uint8_t id = 1; id <= 3; id++) r.drv.send(id, LightCommand::on(static_cast<uint8_t>(1 + (round + id) % 250)), true);
    r.run(200);
  }
  r.run(3000);
  TEST_ASSERT_TRUE(r.adv.started.size() >= 1100);
  TEST_ASSERT_TRUE(r.drv.idle());
  TEST_ASSERT_EQUAL(0, r.drv.queueDepth());
  r.order.clear();
  r.adv.failNext = true;
  r.drv.send(1, LightCommand::on(7), true);
  r.drv.send(2, LightCommand::on(7), true);
  r.drv.send(3, LightCommand::on(7), true);
  r.runTracking(400, {1, 2, 3});
  TEST_ASSERT_TRUE(r.order.size() >= 3);
  TEST_ASSERT_EQUAL(1, r.order[0]);
  TEST_ASSERT_EQUAL(2, r.order[1]);
  TEST_ASSERT_EQUAL(3, r.order[2]);
}

// O-10: 16 bulbs set at once reach the last one within 450 ms (60 ms a light made it 0.9 s), and
// every one still gets its value 3 times within 3 s (the first send and two refreshes)
static void test_a_rush_reaches_every_light_fast() {
  Rig r;
  r.drv.tunables().refresh1Ms = 120;
  r.drv.tunables().refresh2Ms = 1000;
  r.drv.tunables().busyDurMs = 20;
  for (uint8_t id = 1; id <= 16; id++) r.drv.send(id, LightCommand::on(200), true);
  r.run(3000);
  TEST_ASSERT_TRUE(r.adv.started.size() >= 48);
  const uint32_t last = r.adv.started[15].at - r.adv.started[0].at;
  TEST_ASSERT_TRUE_MESSAGE(last <= 450, std::to_string(last).c_str());
  // the first sends were short, the refreshes full length
  TEST_ASSERT_UINT32_WITHIN(1, 30, r.adv.started[1].at - r.adv.started[0].at);
  TEST_ASSERT_TRUE(r.drv.idle());
  // and a light changed on its own still gets the full burst
  const size_t before = r.adv.started.size();
  r.drv.send(1, LightCommand::on(10), true);
  r.drv.send(2, LightCommand::on(10), true);
  r.run(200);
  TEST_ASSERT_EQUAL_UINT32(60, r.adv.started[before + 1].at - r.adv.started[before].at);
}

// 0.29.0: a fader dragged over a group of 8 bulbs (a new value for every one each 50 ms). With
// the rush's own gap (busyGapMs 3) a pass over the group takes 8 x 23 ms: each bulb hears its
// newest value at least every 8 sends, in the same order every pass, none skipped. Once the
// fader stops, a lone change gets the normal burst and gap again.
static void test_a_group_fader_passes_tightly() {
  Rig r;
  r.drv.tunables().refresh1Ms = 120;
  r.drv.tunables().refresh2Ms = 1000;
  r.drv.tunables().busyDurMs = 20;
  r.drv.tunables().busyGapMs = 3;
  for (int step = 1; step <= 40; step++) {
    for (uint8_t id = 1; id <= 8; id++) r.drv.send(id, LightCommand::on(static_cast<uint8_t>(step * 3)), false);
    r.run(50);
  }
  const size_t n = r.adv.started.size();
  TEST_ASSERT_TRUE_MESSAGE(n >= 80, std::to_string(n).c_str());  // 2 s at 23 ms a send: about 87
  // every send 23 ms after the one before (20 ms on air, 3 ms gap)
  for (size_t i = 1; i < n; i++) TEST_ASSERT_UINT32_WITHIN(1, 23, r.adv.started[i].at - r.adv.started[i - 1].at);
  // the fader stops: the rush ends once the queue empties; a lone change is a full 50 ms + 10 ms
  r.run(3000);
  TEST_ASSERT_TRUE(r.drv.idle());
  // and every bulb ends on the fader's last value
  for (uint8_t id = 1; id <= 8; id++) {
    LightCommand c;
    TEST_ASSERT_TRUE(r.drv.lastSent(id, c));
    TEST_ASSERT_TRUE(c == LightCommand::on(120));
  }
  const size_t before = r.adv.started.size();
  r.drv.send(1, LightCommand::on(1), true);
  r.drv.send(2, LightCommand::on(1), true);
  r.run(200);
  TEST_ASSERT_EQUAL_UINT32(60, r.adv.started[before + 1].at - r.adv.started[before].at);
}

// Without busyGapMs the rush keeps the normal gap (as before 0.29.0)
static void test_rush_gap_off_keeps_normal_gap() {
  Rig r;
  r.drv.tunables().refresh1Ms = 120;
  r.drv.tunables().busyDurMs = 20;
  for (uint8_t id = 1; id <= 8; id++) r.drv.send(id, LightCommand::on(200), true);
  r.run(400);
  TEST_ASSERT_TRUE(r.adv.started.size() >= 8);
  for (size_t i = 1; i < 8; i++) TEST_ASSERT_UINT32_WITHIN(1, 30, r.adv.started[i].at - r.adv.started[i - 1].at);
}

// T-18: the radio refuses every start for 5 s (seen mid-cue: the controller reporting advertising
// errors) while three lights change 50 times. Once it's back each light gets its newest value,
// once: no burst of the stale ones, nothing sent while it was down.
static void test_radio_down_then_recovers() {
  Rig r;
  r.adv.failUntil = r.clock.ms + 5000;
  for (int i = 1; i <= 50; i++) {
    for (uint8_t id = 1; id <= 3; id++) r.drv.send(id, LightCommand::on(static_cast<uint8_t>(i)), true);
    r.run(100);
  }
  TEST_ASSERT_EQUAL(0, r.adv.started.size());
  TEST_ASSERT_TRUE(r.adv.attempts > 0);
  r.run(2000);
  TEST_ASSERT_EQUAL(3, r.adv.started.size());
  for (uint8_t id = 1; id <= 3; id++) {
    LightCommand last;
    TEST_ASSERT_TRUE(r.drv.lastSent(id, last));
    TEST_ASSERT_TRUE(last == LightCommand::on(50));
  }
  for (const auto &p : r.adv.started) TEST_ASSERT_TRUE(p.at >= r.adv.failUntil);
  TEST_ASSERT_TRUE(r.drv.idle());
}

// ---- Group send (0.35.0) ----

// The group packet for this value with this sequence number (kind 4, group 1: the defaults)
static std::vector<uint8_t> groupAdv(const LightCommand &cmd, uint8_t seq, uint8_t kind = 4, uint8_t addr = 1) {
  fastcon::Encoder e;
  e.setMeshKey(KEY);
  e.setSequence(seq);
  uint8_t payload[fastcon::kPayloadSize];
  const size_t n = e.encodeAddressed(kind, addr, 0, cmd, payload);
  uint8_t adv[fastcon::kMaxAdvSize];
  const size_t len = fastcon::Encoder::buildAdv(payload, n, adv);
  return std::vector<uint8_t>(adv, adv + len);
}

// Off (the default): three bulbs with one value still get a packet each
void test_group_send_off_by_default() {
  Rig r;
  const LightCommand v = LightCommand::on(80);
  for (uint8_t id = 1; id <= 3; id++) r.drv.send(id, v, false);
  r.run(500);
  TEST_ASSERT_EQUAL(3, r.adv.started.size());
  TEST_ASSERT_EQUAL(0, r.drv.groupSends());
}

// On: three bulbs due one value get one group packet, and all three count it as sent
void test_group_send_one_packet_for_all() {
  Rig r;
  r.drv.tunables().groupSend = true;
  r.drv.tunables().groupKind = 6, r.drv.tunables().groupAddr = 0xff;
  const LightCommand v = LightCommand::color(100, 10, 20, 30);
  for (uint8_t id = 1; id <= 3; id++) r.drv.send(id, v, false);
  r.run(500);
  TEST_ASSERT_EQUAL(1, r.adv.started.size());
  TEST_ASSERT_TRUE(groupAdv(v, 0, 6, 0xff) == r.adv.started[0].data);
  TEST_ASSERT_EQUAL(1, r.drv.groupSends());
  TEST_ASSERT_TRUE(r.drv.idle());
  for (uint8_t id = 1; id <= 3; id++) {
    LightCommand last;
    TEST_ASSERT_TRUE(r.drv.lastSent(id, last));
    TEST_ASSERT_TRUE(last == v);
  }
  // The same value again is skipped as unchanged, as for single sends
  for (uint8_t id = 1; id <= 3; id++) r.drv.send(id, v, false);
  r.run(200);
  TEST_ASSERT_EQUAL(1, r.adv.started.size());
}

// A fade over the group: every step is one packet, so each bulb gets every step
void test_group_send_a_fade() {
  Rig r;
  r.drv.tunables().groupSend = true;
  for (int step = 1; step <= 10; step++) {
    for (uint8_t id = 1; id <= 8; id++) r.drv.send(id, LightCommand::on(static_cast<uint8_t>(step * 10)), false);
    r.run(60);  // one send time + gap
  }
  TEST_ASSERT_EQUAL(10, r.adv.started.size());
  TEST_ASSERT_EQUAL(10, r.drv.groupSends());
  TEST_ASSERT_TRUE(groupAdv(LightCommand::on(100), 9) == r.adv.started[9].data);
}

// Different values, or one bulb holding another value: one packet per bulb, as before
void test_group_send_only_when_all_agree() {
  Rig r;
  r.drv.tunables().groupSend = true;
  r.drv.send(1, LightCommand::on(50), false);
  r.drv.send(2, LightCommand::on(60), false);
  r.drv.send(3, LightCommand::on(50), false);
  r.run(500);
  TEST_ASSERT_EQUAL(3, r.adv.started.size());
  TEST_ASSERT_EQUAL(0, r.drv.groupSends());

  // 1 and 3 go to 60: light 2 already has 60, so one packet does
  r.drv.send(1, LightCommand::on(60), false);
  r.drv.send(3, LightCommand::on(60), false);
  r.run(200);
  TEST_ASSERT_EQUAL(4, r.adv.started.size());
  TEST_ASSERT_EQUAL(1, r.drv.groupSends());

  // One light alone changes: its own packet (a group one would be the same, but is no gain)
  r.drv.send(2, LightCommand::on(70), false);
  r.run(200);
  TEST_ASSERT_EQUAL(5, r.adv.started.size());
  TEST_ASSERT_EQUAL(1, r.drv.groupSends());
  std::vector<uint8_t> single = r.adv.started[4].data;
  TEST_ASSERT_TRUE(expectedAdv(2, LightCommand::on(70), 4) == single);
}

// After a group packet, each bulb's refreshes go out as its own single packet
void test_group_send_refreshes_are_single() {
  Rig r;
  r.drv.tunables().groupSend = true;
  r.drv.tunables().refresh1Ms = 120;
  const LightCommand v = LightCommand::on(90);
  for (uint8_t id = 1; id <= 3; id++) r.drv.send(id, v, false);
  r.run(600);
  TEST_ASSERT_EQUAL(4, r.adv.started.size());  // the group packet, then a refresh each
  TEST_ASSERT_EQUAL(1, r.drv.groupSends());
  for (size_t k = 1; k <= 3; k++) {
    bool matched = false;
    for (uint8_t id = 1; id <= 3; id++)
      for (uint8_t seq = 1; seq <= 3; seq++) matched = matched || expectedAdv(id, v, seq) == r.adv.started[k].data;
    TEST_ASSERT_TRUE_MESSAGE(matched, "a refresh is a single-light packet");
  }
}

// A refused start leaves every value waiting; it goes once the radio takes it
void test_group_send_refused_then_sent() {
  Rig r;
  r.drv.tunables().groupSend = true;
  r.adv.failNext = true;
  const LightCommand v = LightCommand::on(40);
  for (uint8_t id = 1; id <= 4; id++) r.drv.send(id, v, false);
  r.run(500);
  TEST_ASSERT_EQUAL(1, r.adv.started.size());
  TEST_ASSERT_EQUAL(1, r.drv.groupSends());
  TEST_ASSERT_TRUE(r.drv.idle());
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
  RUN_TEST(test_refreshes_have_fresh_sequence_numbers);
  RUN_TEST(test_a_new_value_starts_the_refreshes_over);
  RUN_TEST(test_keep_alive_resends_a_held_value);
  RUN_TEST(test_keep_alive_waits_its_turn);
  RUN_TEST(test_refused_starts_back_off);
  RUN_TEST(test_clear_queue_owes_the_values);
  RUN_TEST(test_ring);
  RUN_TEST(test_queue_wraps_and_retries_at_front);
  RUN_TEST(test_a_rush_reaches_every_light_fast);
  RUN_TEST(test_a_group_fader_passes_tightly);
  RUN_TEST(test_rush_gap_off_keeps_normal_gap);
  RUN_TEST(test_radio_down_then_recovers);
  RUN_TEST(test_group_send_off_by_default);
  RUN_TEST(test_group_send_one_packet_for_all);
  RUN_TEST(test_group_send_a_fade);
  RUN_TEST(test_group_send_only_when_all_agree);
  RUN_TEST(test_group_send_refreshes_are_single);
  RUN_TEST(test_group_send_refused_then_sent);
  return UNITY_END();
}
