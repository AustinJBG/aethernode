// The Nodes list: heartbeats round-trip, our own and junk are ignored, quiet nodes are forgotten.
#include <unity.h>

#include <cstring>

#include "aether/peers.h"

using namespace aether;

void setUp() {}
void tearDown() {}

static peers::Info node(const char *id, const char *name) {
  peers::Info i;
  i.id = id;
  i.name = name;
  i.fw = "0.12.0 InDev";
  i.board = "esp32dev";
  i.mode = "wifi";
  i.rssi = -58;
  i.uptimeS = 3600;
  i.lights = 7;
  return i;
}

static void test_heartbeat_round_trip() {
  peers::Info a = node("aethernode-aa34", "booth");
  a.trial = true;
  a.heapKB = 52, a.heapMinKB = 35, a.restart = "crash", a.crashes = 2;
  const std::string hb = peers::heartbeat(a);
  peers::Info b;
  TEST_ASSERT_TRUE(peers::parse(hb.data(), hb.size(), b));
  TEST_ASSERT_EQUAL_STRING("aethernode-aa34", b.id.c_str());
  TEST_ASSERT_EQUAL_STRING("booth", b.name.c_str());
  TEST_ASSERT_EQUAL_STRING("0.12.0 InDev", b.fw.c_str());
  TEST_ASSERT_EQUAL_STRING("esp32dev", b.board.c_str());
  TEST_ASSERT_EQUAL(-58, b.rssi);
  TEST_ASSERT_EQUAL(3600, b.uptimeS);
  TEST_ASSERT_EQUAL(7, b.lights);
  TEST_ASSERT_TRUE(b.trial);
  TEST_ASSERT_EQUAL(52, b.heapKB);
  TEST_ASSERT_EQUAL(35, b.heapMinKB);
  TEST_ASSERT_EQUAL_STRING("crash", b.restart.c_str());
  TEST_ASSERT_EQUAL(2, b.crashes);
  // it's small enough for one UDP packet, and carries no secrets
  TEST_ASSERT_TRUE(hb.size() < 300);
}

static void test_not_heartbeats() {
  peers::Info o;
  const char *bad[] = {"", "{}", "{\"id\":\"x\"}", "{\"aethernode\":2,\"id\":\"x\"}", "{\"aethernode\":1}", "not json",
                       "{\"aethernode\":1,\"id\":\"\"}"};
  for (const char *b : bad) TEST_ASSERT_FALSE_MESSAGE(peers::parse(b, strlen(b), o), b);
  // an Art-Net packet on the port isn't one either
  const char art[] = "Art-Net\0\0\x20";
  TEST_ASSERT_FALSE(peers::parse(art, sizeof(art), o));
}

static void test_table_adds_updates_and_forgets() {
  peers::Table t;
  const std::string me = peers::heartbeat(node("aethernode-aa34", "booth"));
  const std::string b = peers::heartbeat(node("aethernode-bb01", "stage"));
  const std::string c = peers::heartbeat(node("aethernode-cc02", "foh"));
  TEST_ASSERT_FALSE(t.onPacket(me.data(), me.size(), "10.0.20.207", 1000, "aethernode-aa34"));  // ourselves
  TEST_ASSERT_TRUE(t.onPacket(b.data(), b.size(), "10.0.20.31", 1000, "aethernode-aa34"));
  TEST_ASSERT_TRUE(t.onPacket(c.data(), c.size(), "10.0.20.32", 3000, "aethernode-aa34"));
  TEST_ASSERT_EQUAL(2, t.nodes().size());
  TEST_ASSERT_EQUAL_STRING("foh", t.nodes()[0].name.c_str());  // sorted by name
  TEST_ASSERT_EQUAL_STRING("10.0.20.31", t.nodes()[1].ip.c_str());  // the address it came from
  // a renamed node is updated in place, not listed twice
  peers::Info s2 = node("aethernode-bb01", "stage-left");
  const std::string b2 = peers::heartbeat(s2);
  TEST_ASSERT_TRUE(t.onPacket(b2.data(), b2.size(), "10.0.20.40", 15000, "aethernode-aa34"));
  TEST_ASSERT_EQUAL(2, t.nodes().size());
  // foh last heard at 3000: gone after 20 s; stage, heard at 15000, stays
  t.expire(23001);
  TEST_ASSERT_EQUAL(1, t.nodes().size());
  TEST_ASSERT_EQUAL_STRING("stage-left", t.nodes()[0].name.c_str());
  TEST_ASSERT_EQUAL_STRING("10.0.20.40", t.nodes()[0].ip.c_str());
}

static void test_table_is_bounded() {
  peers::Table t;
  char id[32];
  for (int i = 0; i < 40; i++) {
    snprintf(id, sizeof(id), "aethernode-%04x", i);
    const std::string hb = peers::heartbeat(node(id, id));
    t.onPacket(hb.data(), hb.size(), "10.0.0.1", 1000, "me");
  }
  TEST_ASSERT_EQUAL(peers::kMaxPeers, t.nodes().size());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_heartbeat_round_trip);
  RUN_TEST(test_not_heartbeats);
  RUN_TEST(test_table_adds_updates_and_forgets);
  RUN_TEST(test_table_is_bounded);
  return UNITY_END();
}
