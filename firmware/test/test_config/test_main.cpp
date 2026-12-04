// Settings (T-17): every field survives the stored form and the cluster's shared form, each range
// holds at its ends, and the largest settings a node can have read back whole. A field added to
// NodeConfig but missed in configToJson, applyConfigJson or the shared JSON was lost at the next
// restart or cluster sync, and no test would have seen it.
#include <unity.h>

#include <ArduinoJson.h>

#include <cstring>
#include <string>
#include <vector>

#include "aether/config.h"

using namespace aether;

void setUp() {}
void tearDown() {}

// Every field of NodeConfig set to something other than its default, the lights' and groups' too.
// (adminPassCleared aside: it only holds with no admin password, so it has a test of its own.)
static NodeConfig everyField() {
  NodeConfig c;
  c.name = "stage-left-2";
  c.wifiSsid = "Venue";
  c.wifiPass = "wifi-test-value-1";
  c.apPass = "ap-test-value-22";
  c.forceAp = true;
  c.lockPage = true;
  c.apFallbackS = 90;
  c.staticIp = "10.0.20.50";
  c.staticMask = "255.255.255.0";
  c.staticGateway = "10.0.20.1";
  c.staticDns = "10.0.20.2";
  c.universe = 7;
  c.startAddress = 10;
  c.sacn = false;
  c.artnet = false;
  c.multicast = true;
  c.osc = false;
  c.oscPort = 9001;
  c.tz = "GMT0BST,M3.5.0/1,M10.5.0";
  c.ntp = "time.example.org";
  c.localPriority = 120;
  c.sendMs = 35;
  c.bulbBusyMs = 30;
  c.bulbGapMs = 7;
  c.bulbGroupSend = true;
  c.bulbGroupKind = 6;
  c.bulbGroupAddr = 255;
  c.aputureSpeed = 20;
  c.bulbSpeed = 25;
  c.otaFeed = "https://example.org/ota/latest.json";
  c.otaAutoCheck = true;
  c.adminPass = "admin-test-value-3";
  c.apiToken = "token-test-value-4";
  c.clusterApPass = "cluster-ap-value-5";
  c.hasMeshKey = true;
  for (int i = 0; i < 4; i++) c.meshKey[i] = static_cast<uint8_t>(0xA1 + i);
  c.pairGroup = 3;
  c.hasSidusKeys = true;
  for (int i = 0; i < 16; i++) {
    c.sidusNetKey[i] = static_cast<uint8_t>(0x30 + i);
    c.sidusAppKey[i] = static_cast<uint8_t>(0x50 + i);
    c.clusterKey[i] = static_cast<uint8_t>(0x10 + i);
  }
  c.sidusIv = 12345;
  c.sidusAddr = 7;
  c.sidusUsed = {3, 5, 200};  // (kept in order)
  c.clusterName = "Main stage";
  c.clusterChannel = 6;
  c.clusterPriority = 40;
  c.clusterPeers = "10.0.0.5, 10.0.0.6";

  FixtureConfig bulb;  // a BR Mesh bulb
  bulb.lightId = 4;
  bulb.address = 10;
  bulb.personality = Personality::Ch7;
  bulb.name = "Pulpit";
  bulb.whiteRgb = true;
  bulb.rgbWhite[0] = 250, bulb.rgbWhite[1] = 200, bulb.rgbWhite[2] = 180;
  bulb.bulb = "a1b2c3d4e5f6";
  bulb.speed = 40;
  bulb.sentBy = 0x1c8f572e6e7cULL;
  bulb.placed = true, bulb.x = 10, bulb.y = 200;
  c.fixtures.push_back(bulb);

  FixtureConfig ap;  // an Aputure light: every field it has set
  ap.lightId = 9;
  ap.address = 20;
  ap.personality = Personality::Ch9;
  ap.name = "MC Pro";
  ap.whiteRgb = true;
  ap.rgbWhite[0] = 240, ap.rgbWhite[1] = 230, ap.rgbWhite[2] = 220;
  ap.bulb = "00112233445566778899aabbccddeeff";
  ap.aputure = true;
  ap.meshAddr = 0x0100;
  ap.elements = 2;
  for (int i = 0; i < 16; i++) ap.devKey[i] = static_cast<uint8_t>(0x70 + i);
  ap.kelvin = 3200;
  ap.sidusRgb = true;
  ap.speed = 0;
  ap.sentBy = 0x24a1607b9e10ULL;
  ap.placed = true, ap.x = 255, ap.y = 0;
  c.fixtures.push_back(ap);

  GroupConfig front;
  front.id = 5;
  front.name = "Front";
  front.lights = {9, 4};  // (order kept)
  c.groups.push_back(front);
  GroupConfig all;
  all.id = 200;
  all.name = "All";
  all.lights = {4, 9};
  c.groups.push_back(all);
  return c;
}

#define SAME(f) TEST_ASSERT_TRUE_MESSAGE(a.f == b.f, #f)
#define SAME_BYTES(f) TEST_ASSERT_EQUAL_MEMORY_MESSAGE(a.f, b.f, sizeof(a.f), #f)
#define SAME_F(f) TEST_ASSERT_TRUE_MESSAGE(x.f == y.f, "fixture " #f)
#define SAME_F_BYTES(f) TEST_ASSERT_EQUAL_MEMORY_MESSAGE(x.f, y.f, sizeof(x.f), "fixture " #f)

// Every field, one by one (a field the stored form leaves out shows here, named)
static void expectSame(const NodeConfig &a, const NodeConfig &b) {
  SAME(name); SAME(wifiSsid); SAME(wifiPass); SAME(apPass); SAME(forceAp); SAME(lockPage); SAME(apFallbackS);
  SAME(staticIp); SAME(staticMask); SAME(staticGateway); SAME(staticDns);
  SAME(universe); SAME(startAddress); SAME(sacn); SAME(artnet); SAME(multicast); SAME(osc); SAME(oscPort);
  SAME(tz); SAME(ntp); SAME(localPriority); SAME(sendMs); SAME(bulbBusyMs); SAME(bulbGapMs); SAME(bulbGroupSend); SAME(bulbGroupKind); SAME(bulbGroupAddr); SAME(aputureSpeed); SAME(bulbSpeed);
  SAME(otaFeed); SAME(otaAutoCheck);
  SAME(adminPass); SAME(adminPassCleared); SAME(apiToken); SAME(clusterApPass);
  SAME(hasMeshKey); SAME_BYTES(meshKey); SAME(pairGroup);
  SAME(hasSidusKeys); SAME_BYTES(sidusNetKey); SAME_BYTES(sidusAppKey); SAME(sidusIv); SAME(sidusAddr); SAME(sidusUsed);
  SAME(clusterName); SAME_BYTES(clusterKey); SAME(clusterChannel); SAME(clusterPriority); SAME(clusterPeers);
  TEST_ASSERT_EQUAL(a.fixtures.size(), b.fixtures.size());
  for (size_t i = 0; i < a.fixtures.size(); i++) {
    const FixtureConfig &x = a.fixtures[i], &y = b.fixtures[i];
    SAME_F(lightId); SAME_F(address); SAME_F(personality); SAME_F(name); SAME_F(whiteRgb); SAME_F_BYTES(rgbWhite);
    SAME_F(bulb); SAME_F(aputure); SAME_F(meshAddr); SAME_F(elements); SAME_F_BYTES(devKey); SAME_F(kelvin);
    SAME_F(sidusRgb); SAME_F(speed); SAME_F(sentBy); SAME_F(placed); SAME_F(x); SAME_F(y);
  }
  TEST_ASSERT_EQUAL(a.groups.size(), b.groups.size());
  for (size_t i = 0; i < a.groups.size(); i++) {
    TEST_ASSERT_EQUAL(a.groups[i].id, b.groups[i].id);
    TEST_ASSERT_EQUAL_STRING(a.groups[i].name.c_str(), b.groups[i].name.c_str());
    TEST_ASSERT_TRUE(a.groups[i].lights == b.groups[i].lights);
  }
}

// A JSON value as text ("null" when it isn't there)
static std::string textOf(JsonVariantConst v) {
  std::string s;
  serializeJson(v, s);
  return s;
}

// The stored form (secrets included) read back gives the same settings, field by field, and
// writes the same text again. Every top-level key of it differs from the default settings', so a
// field that isn't written can't hide behind a default that happens to match.
void test_every_field_round_trips() {
  const NodeConfig c = everyField();
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(validateConfig(c, err), err.c_str());
  const std::string j = configToJson(c, true);
  TEST_ASSERT_FALSE(j.empty());
  NodeConfig back;
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(j, back, err), err.c_str());
  expectSame(c, back);
  TEST_ASSERT_EQUAL_STRING(j.c_str(), configToJson(back, true).c_str());

  JsonDocument mine, def;
  TEST_ASSERT_TRUE(deserializeJson(mine, j) == DeserializationError::Ok);
  TEST_ASSERT_TRUE(deserializeJson(def, configToJson(NodeConfig(), true)) == DeserializationError::Ok);
  for (JsonPairConst kv : mine.as<JsonObjectConst>()) {
    const char *k = kv.key().c_str();
    if (!strcmp(k, "schemaVersion")) continue;
    TEST_ASSERT_TRUE_MESSAGE(textOf(kv.value()) != textOf(def[k]), k);
  }
  for (JsonPairConst kv : def.as<JsonObjectConst>()) TEST_ASSERT_FALSE_MESSAGE(mine[kv.key().c_str()].isNull(), kv.key().c_str());
}

// "The password was removed on purpose" is kept too (with no password, the only way it holds)
void test_admin_pass_cleared_round_trips() {
  NodeConfig c = everyField();
  c.adminPass.clear();
  c.adminPassCleared = true;
  const std::string j = configToJson(c, true);
  NodeConfig back;
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(j, back, err), err.c_str());
  TEST_ASSERT_TRUE(back.adminPassCleared);
  TEST_ASSERT_TRUE(back.adminPass.empty());
  expectSame(c, back);
  TEST_ASSERT_EQUAL_STRING(j.c_str(), configToJson(back, true).c_str());
}

static bool perNode(const char *key) {
  for (const char *const *k = kPerNodeFields; *k; k++)
    if (!strcmp(*k, key)) return true;
  return false;
}

// A cluster's shared settings: what's shared arrives whole at a member, and the member's own (its
// name, network, inputs, Sidus address, cluster fields) stay as they were. Every key of the stored
// form is checked: a new field is shared unless it's listed in kPerNodeFields.
void test_shared_fields_round_trip() {
  const NodeConfig mine = everyField();
  NodeConfig member;  // its own settings, each different from mine's; the shared ones at defaults
  member.name = "member-2";
  member.wifiSsid = "Other";
  member.wifiPass = "member-wifi-value";
  member.apPass = "member-ap-value";
  member.apFallbackS = 45;
  member.universe = 9;
  member.oscPort = 9100;
  member.localPriority = 70;
  member.sidusAddr = 9;
  member.clusterName = "Main stage";
  for (int i = 0; i < 16; i++) member.clusterKey[i] = mine.clusterKey[i];
  member.clusterChannel = 11;
  member.clusterPriority = 200;
  member.clusterPeers = "192.168.1.9";
  const NodeConfig before = member;

  const std::string shared = sharedConfigJson(mine);
  TEST_ASSERT_FALSE(shared.empty());
  JsonDocument s;
  TEST_ASSERT_TRUE(deserializeJson(s, shared) == DeserializationError::Ok);
  for (const char *const *k = kPerNodeFields; *k; k++) TEST_ASSERT_TRUE_MESSAGE(s[*k].isNull(), *k);  // none sent

  std::string err;
  bool more = true;
  TEST_ASSERT_TRUE_MESSAGE(applySharedConfigJson(shared, member, err, &more), err.c_str());
  TEST_ASSERT_FALSE(more);  // (it had no Sidus addresses the sender didn't)

  JsonDocument m, b, a;
  TEST_ASSERT_TRUE(deserializeJson(m, configToJson(mine, true)) == DeserializationError::Ok);
  TEST_ASSERT_TRUE(deserializeJson(b, configToJson(before, true)) == DeserializationError::Ok);
  TEST_ASSERT_TRUE(deserializeJson(a, configToJson(member, true)) == DeserializationError::Ok);
  auto check = [&](const char *k) {
    const std::string want = perNode(k) ? textOf(b[k]) : textOf(m[k]);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(want.c_str(), textOf(a[k]).c_str(), k);
  };
  for (JsonPairConst kv : m.as<JsonObjectConst>()) check(kv.key().c_str());
  for (JsonPairConst kv : b.as<JsonObjectConst>()) check(kv.key().c_str());
  for (JsonPairConst kv : a.as<JsonObjectConst>()) check(kv.key().c_str());
  // and a few by name
  TEST_ASSERT_EQUAL_STRING("member-2", member.name.c_str());
  TEST_ASSERT_EQUAL_STRING("member-wifi-value", member.wifiPass.c_str());
  TEST_ASSERT_EQUAL(9, member.universe);
  TEST_ASSERT_EQUAL(9, member.sidusAddr);
  TEST_ASSERT_EQUAL(11, member.clusterChannel);
  TEST_ASSERT_EQUAL_STRING(mine.tz.c_str(), member.tz.c_str());
  TEST_ASSERT_EQUAL_STRING(mine.adminPass.c_str(), member.adminPass.c_str());
  TEST_ASSERT_EQUAL_MEMORY(mine.sidusNetKey, member.sidusNetKey, 16);
  TEST_ASSERT_EQUAL(2, member.fixtures.size());
  TEST_ASSERT_EQUAL_MEMORY(mine.fixtures[1].devKey, member.fixtures[1].devKey, 16);
  TEST_ASSERT_EQUAL(2, member.groups.size());
}

// ---- ranges ------------------------------------------------------------------------------------

// The settings each probe starts from: Sidus keys (an Aputure light needs them), and the node's own
// Sidus address out of the probed lights' way
static NodeConfig rangeBase() {
  NodeConfig c;
  c.hasSidusKeys = true;
  c.sidusAddr = 200;
  return c;
}

// Applies `json` over the base settings into `c`. Taken: true. Refused: false, and `c` is
// exactly as it was.
static bool takes(const std::string &json, NodeConfig &c) {
  c = rangeBase();
  const std::string before = configToJson(c, true);
  std::string err;
  if (applyConfigJson(json, c, err)) return true;
  TEST_ASSERT_EQUAL_STRING_MESSAGE(before.c_str(), configToJson(c, true).c_str(), json.c_str());
  return false;
}

struct Range {
  const char *key;
  long lo, hi;
};

// One Aputure light on one channel, with `key` set to n
static std::string lightJson(const char *key, long n) {
  const char *keys[] = {"id", "address", "meshAddr", "elements", "kelvin"};
  const long vals[] = {1, 1, 256, 1, 5600};
  std::string s = R"({"fixtures":[{"type":"aputure","personality":"1ch")";
  bool put = false;
  for (size_t i = 0; i < 5; i++) {
    const bool it = !strcmp(keys[i], key);
    put = put || it;
    s += std::string(",\"") + keys[i] + "\":" + std::to_string(it ? n : vals[i]);
  }
  if (!put) s += std::string(",\"") + key + "\":" + std::to_string(n);
  return s + "}]}";
}

// Each number at lo - 1, lo, hi and hi + 1 (limits as applyConfigJson and validateConfig have
// them): the ends are taken and stored, one past either end is refused and changes nothing
void test_ranges_table() {
  const Range top[] = {{"universe", 1, 63999},   {"startAddress", 1, 512}, {"apFallbackS", 5, 600},
                       {"oscPort", 1024, 65535}, {"pairGroup", 1, 255},    {"localPriority", 1, 200},
                       {"sendMs", 20, 100},      {"aputureSpeed", 0, 100}, {"bulbSpeed", 0, 100},
                       {"bulbBusyMs", 0, 100},   {"bulbGapMs", 1, 20},     {"bulbGroupKind", 0, 15}, {"bulbGroupAddr", 0, 255},
                       {"sidusAddr", 1, 255},    {"clusterChannel", 1, 13}, {"clusterPriority", 0, 255}};
  for (const Range &r : top)
    for (long n : {r.lo - 1, r.lo, r.hi, r.hi + 1}) {
      const std::string j = std::string("{\"") + r.key + "\":" + std::to_string(n) + "}";
      NodeConfig c;
      const bool ok = n >= r.lo && n <= r.hi;
      TEST_ASSERT_TRUE_MESSAGE(takes(j, c) == ok, j.c_str());
      if (!ok) continue;
      JsonDocument d;
      deserializeJson(d, configToJson(c, true));
      TEST_ASSERT_EQUAL_MESSAGE(n, d[r.key].as<long>(), j.c_str());
    }

  // A light's (a light's speed: 0-100, or 255 for its type's default)
  const Range light[] = {{"id", 1, 255},         {"address", 1, 512}, {"meshAddr", 1, 0x7FFF},
                         {"elements", 1, 32},    {"kelvin", 2000, 10000}, {"speed", 0, 100}};
  for (const Range &r : light)
    for (long n : {r.lo - 1, r.lo, r.hi, r.hi + 1}) {
      const std::string j = lightJson(r.key, n);
      NodeConfig c;
      const bool ok = n >= r.lo && n <= r.hi;
      TEST_ASSERT_TRUE_MESSAGE(takes(j, c) == ok, j.c_str());
      if (!ok) continue;
      JsonDocument d;
      deserializeJson(d, configToJson(c, true));
      TEST_ASSERT_EQUAL_MESSAGE(n, d["fixtures"][0][r.key].as<long>(), j.c_str());
    }
  NodeConfig c;
  TEST_ASSERT_TRUE(takes(lightJson("speed", 255), c));
  TEST_ASSERT_EQUAL(255, c.fixtures[0].speed);
  TEST_ASSERT_FALSE(takes(lightJson("speed", 256), c));

  // Text lengths. A blank password, token or cluster password is "keep" (taken, nothing changes).
  struct Len {
    const char *key;
    long lo, hi;
    char fill;
    const char *extra;  // what else it needs
  };
  const Len lens[] = {{"name", 1, 32, 'a', ""},          {"wifiSsid", 0, 32, 's', ""},
                      {"wifiPass", 8, 63, 'w', ""},      {"apPass", 8, 63, 'p', ""},
                      {"clusterApPass", 8, 63, 'c', ""}, {"adminPass", 0, 64, 'd', ""},
                      {"apiToken", 0, 64, 't', ""},      {"tz", 1, 63, 'z', ""},
                      {"ntp", 1, 63, 'n', ""},
                      {"clusterName", 0, 32, 'm', R"(,"clusterKey":"000102030405060708090a0b0c0d0e0f")"}};
  for (const Len &l : lens)
    for (long n : {l.lo - 1, l.lo, l.hi, l.hi + 1}) {
      if (n < 0) continue;
      const std::string j = std::string("{\"") + l.key + "\":\"" + std::string(static_cast<size_t>(n), l.fill) + "\"" + l.extra + "}";
      const bool blankKeeps = n == 0 && strstr("wifiPass apPass clusterApPass adminPass apiToken", l.key);
      const bool ok = blankKeeps || (n >= l.lo && n <= l.hi);
      TEST_ASSERT_TRUE_MESSAGE(takes(j, c) == ok, j.c_str());
      if (!ok) continue;
      JsonDocument d;
      deserializeJson(d, configToJson(c, true));
      TEST_ASSERT_EQUAL_MESSAGE(n, strlen(d[l.key] | ""), j.c_str());
    }
}

// The largest settings a node can have: every light ID there is (255, on one channel each), the
// most groups, each holding every light, and every name and text at its longest. They pass the
// checks, read back whole, and write the same text again; one more of anything is refused.
void test_largest_config_parses() {
  NodeConfig c;
  c.name = std::string(32, 'n');
  c.wifiSsid = std::string(32, 's');
  c.wifiPass = c.apPass = c.clusterApPass = std::string(63, 'p');
  c.adminPass = c.apiToken = std::string(64, 'a');
  c.tz = std::string(63, 'z');
  c.ntp = std::string(63, 't');
  c.clusterName = std::string(32, 'c');
  for (int i = 0; i < 16; i++) c.clusterKey[i] = static_cast<uint8_t>(i + 1);
  for (int id = 1; id <= 255; id++) {
    FixtureConfig f;
    f.lightId = static_cast<uint8_t>(id);
    f.address = static_cast<uint16_t>(id);
    f.personality = Personality::Ch1;
    f.name = std::string(32, 'L');
    f.bulb = std::string(32, 'b');
    f.sentBy = 0x1c8f572e6e7cULL;
    f.speed = 40;
    f.placed = true, f.x = 255, f.y = 255;
    c.fixtures.push_back(f);
  }
  for (int g = 1; g <= static_cast<int>(kMaxGroups); g++) {
    GroupConfig gr;
    gr.id = static_cast<uint8_t>(g);
    gr.name = std::string(32, 'G');
    for (int id = 1; id <= 255; id++) gr.lights.push_back(static_cast<uint8_t>(id));
    c.groups.push_back(gr);
  }
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(validateConfig(c, err), err.c_str());
  TEST_ASSERT_EQUAL(0, freeLightId(c));  // no light ID left
  const std::string j = configToJson(c, true);
  TEST_ASSERT_FALSE(j.empty());
  NodeConfig back;
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(j, back, err), err.c_str());
  TEST_ASSERT_EQUAL(255, back.fixtures.size());
  TEST_ASSERT_EQUAL(kMaxGroups, back.groups.size());
  TEST_ASSERT_EQUAL(255, back.groups[kMaxGroups - 1].lights.size());
  TEST_ASSERT_EQUAL(255, back.fixtures[254].lightId);
  TEST_ASSERT_EQUAL(255, back.fixtures[254].address);
  expectSame(c, back);
  TEST_ASSERT_EQUAL_STRING(j.c_str(), configToJson(back, true).c_str());

  // one more group, or a name one longer, is refused
  NodeConfig more = c;
  GroupConfig extra;
  extra.id = static_cast<uint8_t>(kMaxGroups + 1);
  extra.name = "extra";
  more.groups.push_back(extra);
  TEST_ASSERT_FALSE(validateConfig(more, err));
  more = c;
  more.groups[0].name += 'G';
  TEST_ASSERT_FALSE(validateConfig(more, err));
  more = c;
  more.fixtures[0].name += 'L';
  TEST_ASSERT_FALSE(validateConfig(more, err));
  more = c;
  more.name += 'n';
  TEST_ASSERT_FALSE(validateConfig(more, err));
  more = c;
  more.clusterName += 'c';
  TEST_ASSERT_FALSE(validateConfig(more, err));
}

// 0.29.0: the send time while several bulbs change is 0 (the normal one) or 5-100 ms (10-100 before
// 0.33.2): 1-4 is refused and changes nothing
void test_bulb_busy_gap_in_range() {
  for (long n : {1L, 4L}) {
    NodeConfig c;
    const std::string before = configToJson(c, true);
    std::string err;
    TEST_ASSERT_FALSE(applyConfigJson(("{\"bulbBusyMs\":" + std::to_string(n) + "}").c_str(), c, err));
    TEST_ASSERT_EQUAL_STRING(before.c_str(), configToJson(c, true).c_str());
  }
  NodeConfig c;
  std::string err;
  TEST_ASSERT_TRUE(applyConfigJson("{\"bulbBusyMs\":5,\"bulbGapMs\":20}", c, err));
  TEST_ASSERT_EQUAL(5, c.bulbBusyMs);
  TEST_ASSERT_EQUAL(20, c.bulbGapMs);
  NodeConfig d;
  TEST_ASSERT_EQUAL(20, d.bulbBusyMs);  // the defaults
  TEST_ASSERT_EQUAL(3, d.bulbGapMs);
}

// 0.33.0: a light's place on the map, "pos": [x, y] at 0-255, [] to take it off. A list or an edit
// that leaves it out keeps it, and anything else is refused and changes nothing.
void test_map_position() {
  const char *light = R"({"fixtures":[{"id":3,"address":1,"personality":"1ch")";
  NodeConfig c;
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(std::string(light) + R"(,"pos":[0,255]}]})", c, err), err.c_str());
  TEST_ASSERT_TRUE(c.fixtures[0].placed);
  TEST_ASSERT_EQUAL(0, c.fixtures[0].x);
  TEST_ASSERT_EQUAL(255, c.fixtures[0].y);
  JsonDocument d;
  deserializeJson(d, configToJson(c, true));
  TEST_ASSERT_EQUAL_STRING("[0,255]", textOf(d["fixtures"][0]["pos"]).c_str());

  const std::string placed = configToJson(c, true);
  for (const char *bad : {"[256,0]", "[0,-1]", "[1]", "[1,2,3]", "\"1,2\"", "[1.5,2]", "[\"a\",2]"}) {
    TEST_ASSERT_FALSE_MESSAGE(applyConfigJson(std::string(light) + ",\"pos\":" + bad + "}]}", c, err), bad);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(placed.c_str(), configToJson(c, true).c_str(), bad);
  }

  // left out, in the whole list or in one light's edit: kept
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(std::string(light) + R"(,"name":"Desk"}]})", c, err), err.c_str());
  TEST_ASSERT_TRUE(c.fixtures[0].placed && c.fixtures[0].x == 0 && c.fixtures[0].y == 255);
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(R"({"lightEdits":[{"id":3,"name":"Pulpit"}]})", c, err), err.c_str());
  TEST_ASSERT_TRUE(c.fixtures[0].placed && c.fixtures[0].x == 0 && c.fixtures[0].y == 255);
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(R"({"lightEdits":[{"id":3,"pos":[128,64]}]})", c, err), err.c_str());
  TEST_ASSERT_TRUE(c.fixtures[0].x == 128 && c.fixtures[0].y == 64);
  TEST_ASSERT_EQUAL_STRING("Pulpit", c.fixtures[0].name.c_str());
  // [] takes it off the map, and the stored form leaves it out
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(R"({"lightEdits":[{"id":3,"pos":[]}]})", c, err), err.c_str());
  TEST_ASSERT_FALSE(c.fixtures[0].placed);
  TEST_ASSERT_TRUE(configToJson(c, true).find("\"pos\"") == std::string::npos);

  // A key this firmware doesn't know is read past, as firmware from before 0.33.0 reads "pos": the
  // light and everything else in it are kept
  NodeConfig o;
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(std::string(light) + R"(,"name":"New","later":[1,2],"more":{"a":1}}]})", o, err), err.c_str());
  TEST_ASSERT_EQUAL(1, o.fixtures.size());
  TEST_ASSERT_EQUAL_STRING("New", o.fixtures[0].name.c_str());
}

// The other members' addresses (0.36.0): IPv4 addresses, each node's own
void test_cluster_peers() {
  NodeConfig c;
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson("{\"clusterPeers\":\"10.10.0.164, 10.10.0.208\"}", c, err), err.c_str());
  TEST_ASSERT_EQUAL_STRING("10.10.0.164, 10.10.0.208", c.clusterPeers.c_str());
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson("{\"clusterPeers\":\"\"}", c, err), err.c_str());
  TEST_ASSERT_TRUE(c.clusterPeers.empty());
  for (const char *bad : {"10.10.0", "10.10.0.300", "node.local", "10.10.0.1,x"}) {
    NodeConfig d;
    const std::string j = std::string("{\"clusterPeers\":\"") + bad + "\"}";
    TEST_ASSERT_FALSE_MESSAGE(applyConfigJson(j.c_str(), d, err), bad);
    TEST_ASSERT_TRUE(d.clusterPeers.empty());
  }
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_cluster_peers);
  RUN_TEST(test_bulb_busy_gap_in_range);
  RUN_TEST(test_every_field_round_trips);
  RUN_TEST(test_admin_pass_cleared_round_trips);
  RUN_TEST(test_shared_fields_round_trip);
  RUN_TEST(test_ranges_table);
  RUN_TEST(test_largest_config_parses);
  RUN_TEST(test_map_position);
  return UNITY_END();
}
