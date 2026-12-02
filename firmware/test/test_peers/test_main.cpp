// The Nodes list: heartbeats round-trip, our own and junk are ignored, quiet nodes are forgotten.
#include <unity.h>

#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "aether/config.h"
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

// Heartbeats are unsigned: anyone on the network can send one. Only what a node could have sent is
// kept (a name with a quote in it used to run as script in the Nodes list).
static void test_heartbeat_text_is_cleaned() {
  const char *evil = "{\"aethernode\":1,\"id\":\"aethernode-bb01\",\"name\":\"x');alert(1);//\",\"fw\":\"<b>0.19</b>\",\"cluster\":\"Bob's \\\"rig\\\"\"}";
  peers::Info i;
  TEST_ASSERT_TRUE(peers::parse(evil, strlen(evil), i));
  TEST_ASSERT_EQUAL_STRING("xalert1", i.name.c_str());
  TEST_ASSERT_EQUAL_STRING("b0.19/b", i.fw.c_str());
  TEST_ASSERT_EQUAL_STRING("Bobs rig", i.cluster.c_str());
  // an ID that isn't one a node can have: not a heartbeat
  const char *badId = "{\"aethernode\":1,\"id\":\"<img src=x>\",\"name\":\"n\"}";
  TEST_ASSERT_FALSE(peers::parse(badId, strlen(badId), i));
}

// A second device announcing itself as a node we know doesn't get its address into the list (the
// page sends the cluster key and passwords to listed addresses), and the row is marked
static void test_second_address_for_one_id() {
  peers::Table t;
  const std::string b = peers::heartbeat(node("aethernode-bb01", "stage"));
  TEST_ASSERT_TRUE(t.onPacket(b.data(), b.size(), "10.0.20.31", 1000, "me"));
  TEST_ASSERT_FALSE(t.onPacket(b.data(), b.size(), "10.0.20.99", 3000, "me"));  // the impostor
  TEST_ASSERT_EQUAL_STRING("10.0.20.31", t.nodes()[0].ip.c_str());
  TEST_ASSERT_FALSE(t.nodes()[0].clash);  // (might still be the node moving address)
  TEST_ASSERT_TRUE(t.onPacket(b.data(), b.size(), "10.0.20.31", 6000, "me"));  // the real one is still there
  TEST_ASSERT_TRUE(t.nodes()[0].clash);
  TEST_ASSERT_EQUAL_STRING("10.0.20.31", t.nodes()[0].ip.c_str());
  // the impostor stops: the mark goes
  TEST_ASSERT_TRUE(t.onPacket(b.data(), b.size(), "10.0.20.31", 30000, "me"));
  TEST_ASSERT_FALSE(t.nodes()[0].clash);
  // a node that really moved (its old address quiet for two heartbeats) is taken at the new one
  TEST_ASSERT_TRUE(t.onPacket(b.data(), b.size(), "10.0.20.40", 41000, "me"));
  TEST_ASSERT_EQUAL_STRING("10.0.20.40", t.nodes()[0].ip.c_str());
  TEST_ASSERT_FALSE(t.nodes()[0].clash);
}

// A-48: a full table used to refuse every newcomer, so 32 made-up nodes kept real ones out
static void test_full_table_drops_the_stalest() {
  peers::Table t;
  char id[32];
  for (int i = 0; i < 32; i++) {
    snprintf(id, sizeof(id), "aethernode-%04x", i);
    const std::string hb = peers::heartbeat(node(id, id));
    TEST_ASSERT_TRUE(t.onPacket(hb.data(), hb.size(), "10.0.0.1", 1000 + 10 * i, "me"));
  }
  const std::string real = peers::heartbeat(node("aethernode-ab12", "stage-left"));
  TEST_ASSERT_TRUE(t.onPacket(real.data(), real.size(), "10.0.20.31", 2000, "me"));
  TEST_ASSERT_EQUAL(peers::kMaxPeers, t.nodes().size());
  bool realIn = false, firstIn = false;
  for (const peers::Info &n : t.nodes()) realIn |= n.id == "aethernode-ab12", firstIn |= n.id == "aethernode-0000";
  TEST_ASSERT_TRUE(realIn);
  TEST_ASSERT_FALSE(firstIn);  // heard longest ago
}

// Stand-in for the firmware's HMAC: a hash keyed by one byte
static peers::Mac fakeMac(uint8_t key) {
  return [key](const char *t, size_t n, uint8_t out[8]) {
    uint64_t h = 1469598103934665603ull ^ key;
    for (size_t i = 0; i < n; i++) h = (h ^ static_cast<uint8_t>(t[i])) * 1099511628211ull;
    for (int i = 0; i < 8; i++) out[i] = static_cast<uint8_t>(h >> (8 * i));
  };
}

// A-48: in a cluster heartbeats are signed with its key. A row signed by our cluster can't be
// taken over by an unsigned heartbeat, nor pushed out of a full table.
static void test_signed_heartbeats() {
  peers::Info me = node("aethernode-ab12", "stage-left");
  me.cluster = "Main stage";
  const std::string hb = peers::heartbeat(me, fakeMac(7));
  peers::Info back;
  TEST_ASSERT_TRUE(peers::parse(hb.data(), hb.size(), back));  // (still read by firmware that doesn't sign)
  TEST_ASSERT_EQUAL_STRING("stage-left", back.name.c_str());
  TEST_ASSERT_TRUE(peers::signedBy(hb.data(), hb.size(), fakeMac(7)));
  TEST_ASSERT_FALSE(peers::signedBy(hb.data(), hb.size(), fakeMac(8)));  // another cluster's key
  std::string changed = hb;
  changed[changed.find("stage-left")] = 'S';
  TEST_ASSERT_FALSE(peers::signedBy(changed.data(), changed.size(), fakeMac(7)));
  const std::string plain = peers::heartbeat(me);
  TEST_ASSERT_FALSE(peers::signedBy(plain.data(), plain.size(), fakeMac(7)));

  peers::Table t;
  t.setCluster("Main stage", fakeMac(7));
  TEST_ASSERT_TRUE(t.onPacket(hb.data(), hb.size(), "10.0.20.31", 1000, "me"));
  TEST_ASSERT_TRUE(t.nodes()[0].sameCluster);
  // the same ID, unsigned, from the same address (a forged source) or another: refused, marked
  TEST_ASSERT_FALSE(t.onPacket(plain.data(), plain.size(), "10.0.20.31", 2000, "me"));
  TEST_ASSERT_FALSE(t.onPacket(plain.data(), plain.size(), "10.0.20.99", 3000, "me"));
  TEST_ASSERT_EQUAL_STRING("10.0.20.31", t.nodes()[0].ip.c_str());
  TEST_ASSERT_TRUE(t.nodes()[0].clash);
  // a flood of made-up nodes doesn't push it out
  char id[32];
  for (int i = 0; i < 40; i++) {
    snprintf(id, sizeof(id), "aethernode-%04x", i);
    const std::string f = peers::heartbeat(node(id, id));
    t.onPacket(f.data(), f.size(), "10.0.0.1", 4000 + i, "me");
  }
  bool in = false;
  for (const peers::Info &n : t.nodes()) in |= n.id == "aethernode-ab12";
  TEST_ASSERT_TRUE(in);
  // the signed node at a new address is taken at once (an unsigned row there was no proof)
  peers::Table u;
  u.setCluster("Main stage", fakeMac(7));
  TEST_ASSERT_TRUE(u.onPacket(plain.data(), plain.size(), "10.0.20.99", 1000, "me"));
  TEST_ASSERT_TRUE(u.onPacket(hb.data(), hb.size(), "10.0.20.31", 2000, "me"));
  TEST_ASSERT_EQUAL_STRING("10.0.20.31", u.nodes()[0].ip.c_str());
  // a cluster name with characters a heartbeat's text drops still matches
  peers::Info bob = node("aethernode-cd34", "pulpit");
  bob.cluster = "Bob's \"rig\" & co";
  const std::string bb = peers::heartbeat(bob, fakeMac(7));
  peers::Table v;
  v.setCluster("Bob's \"rig\" & co", fakeMac(7));
  TEST_ASSERT_TRUE(v.onPacket(bb.data(), bb.size(), "10.0.20.32", 1000, "me"));
  TEST_ASSERT_TRUE(v.nodes()[0].sameCluster);
}

// A-76: a member's clock, from a signed heartbeat only, for a node with none of its own
static void test_a_member_lends_its_clock() {
  peers::Info a = node("aethernode-ab12", "stage-left");
  a.cluster = "Main stage";
  a.clockS = 1764600000;
  const std::string hb = peers::heartbeat(a, fakeMac(7));
  peers::Info back;
  TEST_ASSERT_TRUE(peers::parse(hb.data(), hb.size(), back));
  TEST_ASSERT_EQUAL_UINT32(1764600000u, back.clockS);
  peers::Table t;
  t.setCluster("Main stage", fakeMac(7));
  TEST_ASSERT_EQUAL_UINT32(0, t.clusterClock(1000));
  TEST_ASSERT_TRUE(t.onPacket(hb.data(), hb.size(), "10.0.20.31", 1000, "me"));
  TEST_ASSERT_EQUAL_UINT32(1764600003u, t.clusterClock(4000));  // moved on by the time since
  TEST_ASSERT_EQUAL_UINT32(0, t.clusterClock(1000 + 2 * peers::kIntervalMs));  // not heard lately
  // unsigned, so anyone could have sent it: not taken
  const std::string plain = peers::heartbeat(a);
  peers::Table u;
  u.setCluster("Main stage", fakeMac(7));
  TEST_ASSERT_TRUE(u.onPacket(plain.data(), plain.size(), "10.0.20.31", 1000, "me"));
  TEST_ASSERT_EQUAL_UINT32(0, u.clusterClock(1000));
  // a clock that isn't set isn't sent; a made-up early one isn't read
  a.clockS = 0;
  TEST_ASSERT_TRUE(peers::heartbeat(a).find("clock") == std::string::npos);
  const char early[] = "{\"aethernode\":1,\"id\":\"aethernode-ab12\",\"clock\":5}";
  TEST_ASSERT_TRUE(peers::parse(early, sizeof(early) - 1, back));
  TEST_ASSERT_EQUAL_UINT32(0, back.clockS);
}

// Stand-in for the firmware's HMAC keyed by a whole cluster key
static peers::Mac keyMac(const uint8_t key[16]) {
  const std::vector<uint8_t> k(key, key + 16);
  return [k](const char *t, size_t n, uint8_t out[8]) {
    uint64_t h = 1469598103934665603ull;
    for (uint8_t b : k) h = (h ^ b) * 1099511628211ull;
    for (size_t i = 0; i < n; i++) h = (h ^ static_cast<uint8_t>(t[i])) * 1099511628211ull;
    for (int i = 0; i < 8; i++) out[i] = static_cast<uint8_t>(h >> (8 * i));
  };
}

static std::string hexOf(const uint8_t *p, size_t n, bool upper) {
  std::string s;
  char b[3];
  for (size_t i = 0; i < n; i++) {
    snprintf(b, sizeof(b), upper ? "%02X" : "%02x", p[i]);
    s += b;
  }
  return s;
}

// T-28: a heartbeat goes to the whole network, signed or not, so nothing secret may be in it. It's
// built here as main.cpp's selfInfo() builds it (the name, light count and cluster from the
// settings), from settings with every secret set, and signed with the cluster key: none of the
// secrets is in its bytes, as text, as hex in either case or as raw bytes, and no field names one.
static void test_heartbeat_has_no_secrets() {
  NodeConfig c;
  c.name = "booth-2";
  c.wifiSsid = "Venue";
  c.wifiPass = "wifi-test-value-1";
  c.apPass = "ap-test-value-22";
  c.adminPass = "admin-test-value-3";
  c.apiToken = "token-test-value-4";
  c.clusterApPass = "cluster-ap-value-5";
  c.hasMeshKey = true;
  for (int i = 0; i < 4; i++) c.meshKey[i] = static_cast<uint8_t>(0xA1 + i);
  c.clusterName = "Main stage";
  c.hasSidusKeys = true;
  for (int i = 0; i < 16; i++) {
    c.clusterKey[i] = static_cast<uint8_t>(0x10 + i);
    c.sidusNetKey[i] = static_cast<uint8_t>(0x30 + i);
    c.sidusAppKey[i] = static_cast<uint8_t>(0x50 + i);
  }
  FixtureConfig ap;
  ap.lightId = 1;
  ap.aputure = true;
  ap.meshAddr = 0x0100;
  for (int i = 0; i < 16; i++) ap.devKey[i] = static_cast<uint8_t>(0x70 + i);
  c.fixtures.push_back(ap);

  peers::Info i = node("aethernode-ab12", "x");
  i.name = c.name;
  i.lights = static_cast<uint16_t>(c.fixtures.size());
  i.cluster = c.clusterName;
  i.trial = true;
  i.heapKB = 52, i.heapMinKB = 35, i.restart = "power on", i.crashes = 1;
  i.clockS = 1764600000;
  const std::string hb = peers::heartbeat(i, keyMac(c.clusterKey));
  TEST_ASSERT_TRUE(peers::signedBy(hb.data(), hb.size(), keyMac(c.clusterKey)));  // (the key was used)
  TEST_ASSERT_TRUE(hb.find("booth-2") != std::string::npos);

  for (const std::string *s : {&c.wifiPass, &c.apPass, &c.adminPass, &c.apiToken, &c.clusterApPass})
    TEST_ASSERT_TRUE_MESSAGE(hb.find(*s) == std::string::npos, s->c_str());
  struct Key {
    const char *what;
    const uint8_t *p;
    size_t n;
  };
  const Key keys[] = {{"mesh key", c.meshKey, 4},
                      {"cluster key", c.clusterKey, 16},
                      {"Sidus network key", c.sidusNetKey, 16},
                      {"Sidus app key", c.sidusAppKey, 16},
                      {"device key", c.fixtures[0].devKey, 16}};
  for (const Key &k : keys) {
    TEST_ASSERT_TRUE_MESSAGE(hb.find(hexOf(k.p, k.n, false)) == std::string::npos, k.what);
    TEST_ASSERT_TRUE_MESSAGE(hb.find(hexOf(k.p, k.n, true)) == std::string::npos, k.what);
    TEST_ASSERT_TRUE_MESSAGE(hb.find(std::string(reinterpret_cast<const char *>(k.p), k.n)) == std::string::npos, k.what);
  }
  std::string lower = hb;
  for (char &ch : lower) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
  for (const char *w : {"pass", "key", "token", "secret"}) TEST_ASSERT_TRUE_MESSAGE(lower.find(w) == std::string::npos, w);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_heartbeat_round_trip);
  RUN_TEST(test_not_heartbeats);
  RUN_TEST(test_table_adds_updates_and_forgets);
  RUN_TEST(test_table_is_bounded);
  RUN_TEST(test_heartbeat_text_is_cleaned);
  RUN_TEST(test_second_address_for_one_id);
  RUN_TEST(test_full_table_drops_the_stalest);
  RUN_TEST(test_signed_heartbeats);
  RUN_TEST(test_a_member_lends_its_clock);
  RUN_TEST(test_heartbeat_has_no_secrets);
  return UNITY_END();
}
