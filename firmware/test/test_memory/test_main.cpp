// Per-light state held only for the lights in use (ByLight), and the size budgets that keep the
// 256-entry tables from coming back: they took 45 KB on a chip with under 40 KB free.
#include <unity.h>

#include <cstdlib>

#include <string>

#include "aether/brmesh_driver.h"
#include "aether/by_light.h"
#include "aether/ota_feed.h"
#include "aether/playback.h"

using namespace aether;

void setUp() {}
void tearDown() {}

struct Thing {
  int a = 5;
  bool on = false;
};

static void test_unused_lights_read_as_the_default_and_take_nothing() {
  ByLight<Thing> t;
  const ByLight<Thing> &c = t;
  for (int id = 0; id < 256; id++) {
    TEST_ASSERT_EQUAL(5, c[id].a);
    TEST_ASSERT_FALSE(c[id].on);
    TEST_ASSERT_NULL(c.find(id));
  }
  TEST_ASSERT_EQUAL(0, static_cast<int>(t.count()));  // reading made no entries
  ByLight<int> seven(7);
  TEST_ASSERT_EQUAL(7, static_cast<const ByLight<int> &>(seven)[200]);
  seven[200] = 9;
  TEST_ASSERT_EQUAL(9, seven[200]);
  TEST_ASSERT_EQUAL(7, static_cast<const ByLight<int> &>(seven)[201]);
}

static void test_writing_makes_one_entry_per_light() {
  ByLight<Thing> t;
  t[1].on = true;
  t[255].a = 42;
  t[1].a = 6;  // the same entry again
  TEST_ASSERT_EQUAL(2, static_cast<int>(t.count()));
  TEST_ASSERT_TRUE(t[1].on);
  TEST_ASSERT_EQUAL(6, t[1].a);
  TEST_ASSERT_EQUAL(42, t[255].a);
  TEST_ASSERT_NOT_NULL(t.find(255));
  TEST_ASSERT_NULL(t.find(2));
  int seen = 0, sum = 0;
  for (Thing &x : t) seen++, sum += x.a;  // only the lights that have an entry
  TEST_ASSERT_EQUAL(2, seen);
  TEST_ASSERT_EQUAL(48, sum);
}

// A reference taken to one light's entry must survive entries being made for others (the driver
// and playback hold one while they touch another)
static void test_references_stay_valid_as_lights_are_added() {
  ByLight<Thing> t;
  Thing &first = t[10];
  first.a = 111;
  for (int id = 11; id < 250; id++) t[id].a = id;
  TEST_ASSERT_EQUAL(111, first.a);
  first.a = 222;
  TEST_ASSERT_EQUAL(222, t[10].a);
  TEST_ASSERT_EQUAL(249, t[249].a);
}

static void test_every_light_id_and_the_copy() {
  ByLight<Thing> t;
  for (int id = 1; id <= 255; id++) t[id].a = id;  // every real light ID
  TEST_ASSERT_EQUAL(255, static_cast<int>(t.count()));
  for (int id = 1; id <= 255; id++) TEST_ASSERT_EQUAL(id, t[id].a);
  t[0].a = 1;  // no room left for a 256th: it must not crash or disturb the others
  TEST_ASSERT_EQUAL(255, t[255].a);
  TEST_ASSERT_EQUAL(2, t[2].a);
  ByLight<Thing> copy = t;
  copy[7].a = 700;
  TEST_ASSERT_EQUAL(7, t[7].a);  // a copy is its own
  TEST_ASSERT_EQUAL(700, copy[7].a);
}

// The budgets. On the ESP32 these objects are static: every byte here is a byte the heap never
// gets. Before 0.19.14 BrMeshDriver was 18,616 bytes and Playback 16,584.
static void test_size_budgets() {
  TEST_ASSERT_TRUE_MESSAGE(sizeof(BrMeshDriver) < 4096, "BrMeshDriver has grown past 4 KB: is a per-light table back?");
  TEST_ASSERT_TRUE_MESSAGE(sizeof(Playback) < 4096, "Playback has grown past 4 KB: is a per-light table back?");
}

// Pull updates: the check and the download both start a TLS session, which needs about 45 KB
// free with one 17 KB piece. The live nodes had 38-43 KB, so an install could never start, and the
// check was tried anyway.
// The sanitizer build (native-asan) really is one. If its flags ever stopped reaching the
// compiler, CI would stay green while checking nothing.
static void test_sanitizer_build_is_sanitized() {
#if defined(__SANITIZE_ADDRESS__)
  TEST_ASSERT_TRUE(true);
#else
  // The plain build passes. CI sets AETHER_EXPECT_ASAN=1 when it runs the sanitizer build, from
  // outside the build's flags: if those stop applying as a whole, the flag that says "this should
  // be sanitized" is not lost with them.
  const char *want = getenv("AETHER_EXPECT_ASAN");
#if defined(AETHER_SANITIZED)
  TEST_FAIL_MESSAGE("native-asan was built without AddressSanitizer");
#endif
  if (want && want[0] == '1') TEST_FAIL_MESSAGE("this run was to be checked for memory errors, and was built without AddressSanitizer");
#endif
}

static void test_room_for_tls() {
  using ota_feed::roomForTls;
  TEST_ASSERT_FALSE(roomForTls(43452, 30708, 10240));  // the best of the three nodes on 0.19.11
  TEST_ASSERT_FALSE(roomForTls(38872, 17396, 10240));
  TEST_ASSERT_TRUE(roomForTls(78000, 40000, 10240));   // with the tables gone
  TEST_ASSERT_FALSE(roomForTls(78000, 8180, 10240));   // plenty free, in pieces too small
  TEST_ASSERT_TRUE(roomForTls(46080, 17408, 0));       // inside the task, its stack already taken
  TEST_ASSERT_FALSE(roomForTls(46079, 17408, 0));
  TEST_ASSERT_FALSE(roomForTls(46080 + 10239, 17408, 10240));
  // enough in all and a block big enough for the handshake, but not once the task's stack has
  // been cut out of that block
  TEST_ASSERT_FALSE(roomForTls(60000, 20000, 10240));
  TEST_ASSERT_TRUE(roomForTls(60000, 17408 + 10240, 10240));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_unused_lights_read_as_the_default_and_take_nothing);
  RUN_TEST(test_writing_makes_one_entry_per_light);
  RUN_TEST(test_references_stay_valid_as_lights_are_added);
  RUN_TEST(test_every_light_id_and_the_copy);
  RUN_TEST(test_size_budgets);
  RUN_TEST(test_room_for_tls);
  RUN_TEST(test_sanitizer_build_is_sanitized);
  return UNITY_END();
}
