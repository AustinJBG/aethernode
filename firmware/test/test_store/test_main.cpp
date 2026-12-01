// When settings and the show are written to flash: batched, and a failed write waits before it's
// tried again (it used to be tried on every pass of the loop).
#include <unity.h>

#include "aether/save_timer.h"

using namespace aether;

void setUp() {}
void tearDown() {}

static void test_changes_are_batched() {
  SaveTimer t;
  TEST_ASSERT_FALSE(t.due(1000, 3000));  // nothing changed
  t.markDirty(1000);
  TEST_ASSERT_TRUE(t.dirty());
  TEST_ASSERT_FALSE(t.due(3999, 3000));
  TEST_ASSERT_TRUE(t.due(4000, 3000));
  t.markDirty(3500);  // a later change starts the quiet time again
  TEST_ASSERT_FALSE(t.due(4000, 3000));
  TEST_ASSERT_TRUE(t.due(6500, 3000));
  t.saved();
  TEST_ASSERT_FALSE(t.dirty());
  TEST_ASSERT_FALSE(t.due(99999, 3000));
}

static void test_failed_save_waits_before_the_next_try() {
  SaveTimer t;
  t.markDirty(0);
  TEST_ASSERT_TRUE(t.due(3000, 3000));
  t.failed(3000);
  TEST_ASSERT_EQUAL_UINT32(1, t.failures());
  TEST_ASSERT_TRUE(t.dirty());  // the changes are still waiting
  TEST_ASSERT_FALSE(t.due(3001, 3000));
  TEST_ASSERT_FALSE(t.due(32999, 3000));
  TEST_ASSERT_TRUE(t.due(33000, 3000));  // 30 s after the first failure
  t.failed(33000);
  TEST_ASSERT_EQUAL_UINT32(2, t.failures());
  TEST_ASSERT_FALSE(t.due(332999, 3000));
  TEST_ASSERT_TRUE(t.due(333000, 3000));  // 5 minutes after each one that follows
  t.saved();
  TEST_ASSERT_EQUAL_UINT32(0, t.failures());
  TEST_ASSERT_FALSE(t.dirty());
}

// A save nobody announced (the cluster's show arriving, saved at once) that fails is still tried
// again. It used to fail once and for all: the old show stayed on the flash, and after a restart
// the node sent it to the whole cluster as the newest.
static void test_a_failed_save_is_tried_again_whoever_asked() {
  SaveTimer t;
  TEST_ASSERT_FALSE(t.dirty());
  t.failed(5000);  // saveNow() with no markDirty() before it
  TEST_ASSERT_TRUE(t.dirty());
  TEST_ASSERT_FALSE(t.due(6000, 3000));
  TEST_ASSERT_TRUE(t.due(35000, 3000));  // 30 s after the failure
  t.saved();
  TEST_ASSERT_FALSE(t.dirty());
  TEST_ASSERT_FALSE(t.due(999999, 3000));
}

// A save that always fails, asked about every 10 ms for 10 minutes: 3 tries, not 60,000
static void test_a_failing_save_is_not_retried_every_pass() {
  SaveTimer t;
  t.markDirty(0);
  int tries = 0;
  for (uint32_t now = 0; now <= 600000; now += 10)
    if (t.due(now, 3000)) {
      tries++;
      t.failed(now);
    }
  TEST_ASSERT_EQUAL(3, tries);
  TEST_ASSERT_EQUAL_UINT32(3, t.failures());
}

// Across the 49.7-day wrap of the millisecond clock
static void test_across_the_clock_wrap() {
  SaveTimer t;
  t.markDirty(0xFFFFFF00u);
  TEST_ASSERT_FALSE(t.due(0xFFFFFFF0u, 3000));
  TEST_ASSERT_TRUE(t.due(0xFFFFFF00u + 3000u, 3000));  // 3 s later, past the wrap
  t.failed(0xFFFFFFF0u);
  TEST_ASSERT_FALSE(t.due(0xFFFFFFF0u + 29999u, 3000));
  TEST_ASSERT_TRUE(t.due(0xFFFFFFF0u + 30000u, 3000));
}

// O-03: the cluster writes our data out to compare only when the stores' change count moved,
// when it has more to publish, and once a minute whatever
static void test_cluster_rechecks_only_after_a_change() {
  SaveTimer cfg, show;
  RecheckGate g;
  auto changes = [&] { return cfg.changes() + show.changes(); };
  uint32_t now = 1000, builds = 0;
  auto check = [&](bool more = false) {
    if (g.due(changes(), now, more)) g.built(changes(), now), builds++;
  };
  check();
  TEST_ASSERT_EQUAL(1, builds);  // the first time
  for (int i = 0; i < 20; i++) now += 2000, check();
  TEST_ASSERT_EQUAL(1, builds);  // 40 s of nothing: no more
  show.markDirty(now);
  now += 2000, check();
  TEST_ASSERT_EQUAL(2, builds);  // a show edit: exactly one
  now += 2000, check();
  TEST_ASSERT_EQUAL(2, builds);
  cfg.saved();  // a save with no mark before it (saveNow) counts as a change too
  now += 2000, check();
  TEST_ASSERT_EQUAL(3, builds);
  now += 2000, check(true);  // more to publish
  TEST_ASSERT_EQUAL(4, builds);
  now += RecheckGate::kFullMs, check();  // and once a minute whatever
  TEST_ASSERT_EQUAL(5, builds);
  // a build that didn't happen (no memory) is tried again at the next check
  show.markDirty(now);
  now += 2000;
  TEST_ASSERT_TRUE(g.due(changes(), now, false));
  now += 2000;
  TEST_ASSERT_TRUE(g.due(changes(), now, false));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_cluster_rechecks_only_after_a_change);
  RUN_TEST(test_changes_are_batched);
  RUN_TEST(test_failed_save_waits_before_the_next_try);
  RUN_TEST(test_a_failed_save_is_tried_again_whoever_asked);
  RUN_TEST(test_a_failing_save_is_not_retried_every_pass);
  RUN_TEST(test_across_the_clock_wrap);
  return UNITY_END();
}
