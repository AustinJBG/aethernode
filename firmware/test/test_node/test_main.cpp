// Standalone node: stored settings (JSON), BOOT button gestures, and the core that turns sACN and
// Art-Net into light commands.
#include <unity.h>

#include <ArduinoJson.h>

#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "../fakes.h"
#include "aether/artnet.h"
#include "aether/backup_file.h"
#include "aether/brmesh_driver.h"
#include "aether/button.h"
#include "aether/config.h"
#include "aether/node_core.h"

using namespace aether;

void setUp() {}
void tearDown() {}

// ---- settings ------------------------------------------------------------------------------

void test_config_round_trip_with_secrets() {
  NodeConfig c;
  c.name = "aethernode-1";
  c.wifiSsid = "Production";
  c.wifiPass = "secret-pass";
  c.adminPass = "admin123";
  c.universe = 7;
  c.hasMeshKey = true;
  c.meshKey[0] = 0x32, c.meshKey[1] = 0x39, c.meshKey[2] = 0x30, c.meshKey[3] = 0x37;
  TEST_ASSERT_TRUE(addLight(c, 1));
  TEST_ASSERT_TRUE(addLight(c, 2));

  NodeConfig back;
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(configToJson(c, true), back, err), err.c_str());
  TEST_ASSERT_EQUAL_STRING("aethernode-1", back.name.c_str());
  TEST_ASSERT_EQUAL_STRING("secret-pass", back.wifiPass.c_str());
  TEST_ASSERT_EQUAL_STRING("admin123", back.adminPass.c_str());
  TEST_ASSERT_EQUAL(7, back.universe);
  TEST_ASSERT_TRUE(back.hasMeshKey);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(c.meshKey, back.meshKey, 4);
  TEST_ASSERT_EQUAL(2, back.fixtures.size());
  TEST_ASSERT_EQUAL(6, back.fixtures[1].address);
  TEST_ASSERT_EQUAL_STRING("Light 2", back.fixtures[1].name.c_str());
  // the node that sends to a light in a cluster: kept when left out, "" = the leader
  c.fixtures[0].sentBy = 0x1c8f572e6e7cULL;
  NodeConfig sb;
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(configToJson(c, true), sb, err), err.c_str());
  TEST_ASSERT_TRUE(sb.fixtures[0].sentBy == 0x1c8f572e6e7cULL);
  TEST_ASSERT_TRUE(sb.fixtures[1].sentBy == 0);
  TEST_ASSERT_TRUE(applyConfigJson("{\"fixtures\":[{\"id\":1,\"address\":1,\"name\":\"A\"}]}", sb, err));
  TEST_ASSERT_TRUE(sb.fixtures[0].sentBy == 0x1c8f572e6e7cULL);
  TEST_ASSERT_TRUE(applyConfigJson("{\"fixtures\":[{\"id\":1,\"address\":1,\"sentBy\":\"\"}]}", sb, err));
  TEST_ASSERT_TRUE(sb.fixtures[0].sentBy == 0);
  TEST_ASSERT_FALSE(applyConfigJson("{\"fixtures\":[{\"id\":1,\"address\":1,\"sentBy\":\"nothex\"}]}", sb, err));
}

// A-95: a light edit names the light and what changes; every other light stays as the node has
// it (the page sent its whole cached list, and a stale one deleted lights paired since)
void test_light_edits_change_only_that_light() {
  NodeConfig c;
  c.hasSidusKeys = true;  // (an Aputure light needs them)
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(R"({"fixtures":[{"id":1,"address":1,"name":"A"},{"id":2,"address":6,"name":"B"},)"
                                           R"({"id":3,"address":11,"name":"C","type":"aputure","meshAddr":4,"elements":1,)"
                                           R"("devKey":"01010101010101010101010101010101"}],"groups":[{"id":1,"name":"G","lights":[1,2]}]})",
                                           c, err),
                           err.c_str());
  c.fixtures[1].bulb = "bulb-two";
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(R"({"lightEdits":[{"id":2,"name":"Pulpit","speed":40}]})", c, err), err.c_str());
  TEST_ASSERT_EQUAL(3, c.fixtures.size());
  TEST_ASSERT_EQUAL_STRING("A", c.fixtures[0].name.c_str());
  TEST_ASSERT_EQUAL_STRING("Pulpit", c.fixtures[1].name.c_str());
  TEST_ASSERT_EQUAL(40, c.fixtures[1].speed);
  TEST_ASSERT_EQUAL(6, c.fixtures[1].address);
  TEST_ASSERT_EQUAL_STRING("bulb-two", c.fixtures[1].bulb.c_str());  // from pairing: kept
  TEST_ASSERT_TRUE(c.fixtures[2].aputure);
  TEST_ASSERT_EQUAL(4, c.fixtures[2].meshAddr);
  TEST_ASSERT_EQUAL_HEX8(0x01, c.fixtures[2].devKey[15]);
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(R"({"lightEdits":[{"id":3,"name":"MC Pro"}]})", c, err), err.c_str());
  TEST_ASSERT_TRUE(c.fixtures[2].aputure);
  TEST_ASSERT_EQUAL_HEX8(0x01, c.fixtures[2].devKey[0]);
  // a light that isn't here, or an edit that breaks the rules, changes nothing
  TEST_ASSERT_FALSE(applyConfigJson(R"({"lightEdits":[{"id":9,"name":"X"}]})", c, err));
  TEST_ASSERT_FALSE(applyConfigJson(R"({"lightEdits":[{"id":1,"name":"Y"},{"id":2,"address":1}]})", c, err));
  TEST_ASSERT_EQUAL_STRING("A", c.fixtures[0].name.c_str());
  // removing one light leaves the rest, and takes it out of its groups
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(R"({"removeLights":[1]})", c, err), err.c_str());
  TEST_ASSERT_EQUAL(2, c.fixtures.size());
  TEST_ASSERT_EQUAL(2, c.fixtures[0].lightId);
  TEST_ASSERT_EQUAL(1, c.groups[0].lights.size());
  TEST_ASSERT_EQUAL(2, c.groups[0].lights[0]);
}

// A-110: the most settings a node can have fit the budget the settings file is sized for, and
// read back whole
void test_largest_settings_fit_their_budget() {
  NodeConfig c;
  c.hasSidusKeys = true;
  c.name = std::string(32, 'n');
  c.wifiSsid = std::string(32, 's');
  c.wifiPass = c.apPass = c.clusterApPass = std::string(63, 'p');
  c.adminPass = c.apiToken = std::string(64, 'a');
  c.sidusAddr = 200;
  for (int i = 1; i <= 102; i++) {
    FixtureConfig f;
    f.lightId = static_cast<uint8_t>(i);
    f.address = static_cast<uint16_t>(1 + 5 * (i - 1));
    f.name = std::string(32, 'L');
    f.bulb = std::string(16, 'b');
    f.sentBy = 0x1c8f572e6e7cULL;
    f.speed = 40;
    f.aputure = true;
    f.meshAddr = static_cast<uint16_t>(i);
    c.fixtures.push_back(f);
  }
  for (int g = 1; g <= static_cast<int>(kMaxGroups); g++) {
    GroupConfig gr;
    gr.id = static_cast<uint8_t>(g);
    gr.name = std::string(32, 'G');
    for (int i = 1; i <= 102; i++) gr.lights.push_back(static_cast<uint8_t>(i));
    c.groups.push_back(gr);
  }
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(validateConfig(c, err), err.c_str());
  const std::string j = configToJson(c, true);
  TEST_ASSERT_FALSE(j.empty());
  TEST_ASSERT_TRUE(j.size() > 20000);  // far past what NVS held
  TEST_ASSERT_TRUE(j.size() < kSettingsBudget);
  NodeConfig back;
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(j, back, err), err.c_str());
  TEST_ASSERT_EQUAL(102, back.fixtures.size());
  TEST_ASSERT_EQUAL(kMaxGroups, back.groups.size());
}

void test_public_json_hides_secrets() {
  NodeConfig c;
  c.wifiPass = "secret-pass";
  c.adminPass = "admin123";
  c.hasMeshKey = true;
  c.meshKey[0] = 0xAB;
  const std::string j = configToJson(c, false);
  TEST_ASSERT_TRUE(j.find("secret-pass") == std::string::npos);
  TEST_ASSERT_TRUE(j.find("admin123") == std::string::npos);
  TEST_ASSERT_TRUE(j.find("AB") == std::string::npos);
  TEST_ASSERT_TRUE(j.find("\"meshKeySet\":true") != std::string::npos);
  TEST_ASSERT_TRUE(j.find("\"wifiPassSet\":true") != std::string::npos);
}

void test_blank_secrets_keep_their_value() {
  NodeConfig c;
  c.wifiSsid = "Production";
  c.wifiPass = "secret-pass";
  c.adminPass = "admin123";
  std::string err;
  TEST_ASSERT_TRUE(applyConfigJson(R"({"universe":3,"wifiPass":"","adminPass":"","meshKey":""})", c, err));
  TEST_ASSERT_EQUAL(3, c.universe);
  TEST_ASSERT_EQUAL_STRING("secret-pass", c.wifiPass.c_str());
  TEST_ASSERT_EQUAL_STRING("admin123", c.adminPass.c_str());
  // A different network takes the password sent with it, blank included (open network)
  TEST_ASSERT_TRUE(applyConfigJson(R"({"wifiSsid":"Guest","wifiPass":""})", c, err));
  TEST_ASSERT_EQUAL_STRING("", c.wifiPass.c_str());
  TEST_ASSERT_TRUE(applyConfigJson(R"({"clearAdminPass":true})", c, err));
  TEST_ASSERT_EQUAL_STRING("", c.adminPass.c_str());
}

// Settings from 0.9.0-0.9.1 can hold DMX lights: they load without them
void test_old_dmx_lights_dropped() {
  NodeConfig c;
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(R"({"dmxOut":"sacn","fixtures":[{"id":1,"address":1},
    {"id":200,"address":6,"type":"dmx","outAddress":1,"layout":"dim,r,g,b"},{"id":2,"address":11,"type":"mesh"}]})", c, err),
                           err.c_str());
  TEST_ASSERT_EQUAL(2, c.fixtures.size());
  TEST_ASSERT_EQUAL(1, c.fixtures[0].lightId);
  TEST_ASSERT_EQUAL(2, c.fixtures[1].lightId);
}

void test_bad_config_rejected_and_unchanged() {
  NodeConfig c;
  std::string err;
  TEST_ASSERT_FALSE(applyConfigJson(R"({"universe":0})", c, err));
  TEST_ASSERT_FALSE(applyConfigJson(R"({"universe":"7"})", c, err));
  TEST_ASSERT_FALSE(applyConfigJson(R"({"name":"Bad Name"})", c, err));
  TEST_ASSERT_FALSE(applyConfigJson(R"({"apPass":"short"})", c, err));
  TEST_ASSERT_FALSE(applyConfigJson(R"({"wifiSsid":"x","wifiPass":"short"})", c, err));
  TEST_ASSERT_FALSE(applyConfigJson(R"({"meshKey":"12345"})", c, err));
  TEST_ASSERT_FALSE(applyConfigJson("not json", c, err));
  // overlapping lights
  TEST_ASSERT_FALSE(applyConfigJson(R"({"fixtures":[{"id":1,"address":1},{"id":2,"address":3}]})", c, err));
  // same light twice
  TEST_ASSERT_FALSE(applyConfigJson(R"({"fixtures":[{"id":1,"address":1},{"id":1,"address":20}]})", c, err));
  // doesn't fit
  TEST_ASSERT_FALSE(applyConfigJson(R"({"fixtures":[{"id":1,"address":510}]})", c, err));
  TEST_ASSERT_EQUAL(1, c.universe);
  TEST_ASSERT_EQUAL_STRING("aethernode", c.name.c_str());
  TEST_ASSERT_EQUAL(0, c.fixtures.size());
}

void test_next_free_address_fills_gaps() {
  NodeConfig c;
  std::string err;
  TEST_ASSERT_TRUE(applyConfigJson(R"({"fixtures":[{"id":1,"address":1},{"id":3,"address":11}]})", c, err));
  TEST_ASSERT_EQUAL(6, nextFreeAddress(c));  // gap at 6-10
  TEST_ASSERT_TRUE(addLight(c, 4));
  TEST_ASSERT_EQUAL(16, nextFreeAddress(c));
  c.startAddress = 100;
  TEST_ASSERT_EQUAL(100, nextFreeAddress(c));
  c.startAddress = 509;
  TEST_ASSERT_EQUAL(0, nextFreeAddress(c));  // 509-513 doesn't fit
  TEST_ASSERT_FALSE(addLight(c, 9));
  TEST_ASSERT_TRUE(addLight(c, 1));  // already listed: fine, unchanged
  TEST_ASSERT_TRUE(removeLight(c, 3));
  TEST_ASSERT_EQUAL(2, c.fixtures.size());
}

void test_groups_round_trip_and_follow_lights() {
  NodeConfig c;
  std::string err;
  TEST_ASSERT_TRUE(applyConfigJson(R"({"fixtures":[{"id":1,"address":1},{"id":2,"address":6},{"id":3,"address":11}],
    "groups":[{"id":1,"name":"Stage","lights":[3,1,1]},{"id":4,"name":"House","lights":[2]}]})", c, err));
  TEST_ASSERT_EQUAL(2, c.groups.size());
  TEST_ASSERT_EQUAL(2, c.groups[0].lights.size());  // listed twice: once
  TEST_ASSERT_EQUAL(3, c.groups[0].lights[0]);      // order kept
  TEST_ASSERT_NOT_NULL(findGroup(c, 4));
  TEST_ASSERT_NULL(findGroup(c, 2));
  // Survives the stored form
  NodeConfig d;
  TEST_ASSERT_TRUE(applyConfigJson(configToJson(c, true), d, err));
  TEST_ASSERT_EQUAL(2, d.groups.size());
  TEST_ASSERT_EQUAL_STRING("House", d.groups[1].name.c_str());
  // A removed light leaves its groups, also when the page sends the fixture list
  TEST_ASSERT_TRUE(removeLight(c, 3));
  TEST_ASSERT_EQUAL(1, c.groups[0].lights.size());
  TEST_ASSERT_TRUE(applyConfigJson(R"({"fixtures":[{"id":1,"address":1}]})", c, err));
  TEST_ASSERT_EQUAL(0, c.groups[1].lights.size());
  // Bad groups are refused and change nothing
  TEST_ASSERT_FALSE(applyConfigJson(R"({"groups":[{"id":1,"name":"A"},{"id":1,"name":"B"}]})", c, err));
  TEST_ASSERT_FALSE(applyConfigJson(R"({"groups":[{"id":2,"name":""}]})", c, err));
  TEST_ASSERT_FALSE(applyConfigJson(R"({"groups":[{"id":2,"name":"A","lights":[0]}]})", c, err));
  TEST_ASSERT_EQUAL(2, c.groups.size());
  TEST_ASSERT_TRUE(applyConfigJson(R"({"groups":[]})", c, err));
  TEST_ASSERT_EQUAL(0, c.groups.size());
}

void test_reset_network_keeps_lights_and_key() {
  NodeConfig c;
  c.name = "aethernode-7";
  c.wifiSsid = "Production";
  c.wifiPass = "secret-pass";
  c.apPass = "changed-pass";
  c.adminPass = "admin123";
  c.apiToken = "old-one";
  c.clusterName = "stage";
  c.hasMeshKey = true;
  addLight(c, 1);
  resetNetwork(c);
  TEST_ASSERT_TRUE(c.apiToken.empty());     // a new one is made at the next start
  TEST_ASSERT_TRUE(c.clusterName.empty());  // and the node is out of its cluster
  TEST_ASSERT_EQUAL_STRING("", c.wifiSsid.c_str());
  TEST_ASSERT_EQUAL_STRING("aethernode", c.apPass.c_str());
  TEST_ASSERT_EQUAL_STRING("", c.adminPass.c_str());
  TEST_ASSERT_EQUAL_STRING("aethernode-7", c.name.c_str());
  TEST_ASSERT_TRUE(c.hasMeshKey);
  TEST_ASSERT_EQUAL(1, c.fixtures.size());
}

// ---- button --------------------------------------------------------------------------------

static ButtonGesture::Event hold(ButtonGesture &b, uint32_t &t, uint32_t ms, bool down) {
  ButtonGesture::Event got = ButtonGesture::Event::None;
  for (uint32_t i = 0; i < ms; i += 5) {
    const ButtonGesture::Event e = b.update(down, t);
    if (e != ButtonGesture::Event::None) got = e;
    t += 5;
  }
  return got;
}

void test_button_gestures() {
  using E = ButtonGesture::Event;
  ButtonGesture b;
  uint32_t t = 0;
  TEST_ASSERT_TRUE(hold(b, t, 100, false) == E::None);
  TEST_ASSERT_TRUE(hold(b, t, 200, true) == E::None);
  TEST_ASSERT_TRUE(hold(b, t, 100, false) == E::Press);

  TEST_ASSERT_TRUE(hold(b, t, 10, true) == E::None);  // bounce: too short to count
  TEST_ASSERT_TRUE(hold(b, t, 100, false) == E::None);

  TEST_ASSERT_TRUE(hold(b, t, 2000, true) == E::None);  // 2 s: deliberately nothing
  TEST_ASSERT_TRUE(hold(b, t, 100, false) == E::None);

  TEST_ASSERT_TRUE(hold(b, t, 4000, true) == E::None);
  TEST_ASSERT_TRUE(hold(b, t, 100, false) == E::HoldAp);

  TEST_ASSERT_TRUE(hold(b, t, 10500, true) == E::HoldReset);  // fires while held
  TEST_ASSERT_TRUE(hold(b, t, 100, false) == E::None);        // and not again on release
}

// ---- node core -----------------------------------------------------------------------------

struct FakeDriver : OutputDriver {
  std::vector<std::pair<uint16_t, FixtureValues>> sets;
  std::vector<uint16_t> fires;
  bool begin() override { return true; }
  void setFixture(uint16_t id, const FixtureValues &v) override { sets.push_back({id, v}); }
  void fire(uint16_t id) override { fires.push_back(id); }
  std::vector<uint16_t> sleeps;
  void sleep(uint16_t id) override { sleeps.push_back(id); }
  void tick() override {}
  DriverStatus status() const override { return DriverStatus(); }
  const FixtureValues *last(uint16_t id) const {
    for (auto it = sets.rbegin(); it != sets.rend(); ++it)
      if (it->first == id) return &it->second;
    return nullptr;
  }
};

static std::vector<uint8_t> e131(uint16_t universe, uint8_t priority, uint8_t seq, const std::vector<uint8_t> &slots,
                                 uint8_t cidByte = 0xA0, uint8_t options = 0) {
  const size_t n = 126 + slots.size();
  std::vector<uint8_t> p(n, 0);
  auto put16 = [&](size_t at, uint16_t v) { p[at] = v >> 8, p[at + 1] = v & 0xff; };
  auto put32 = [&](size_t at, uint32_t v) { put16(at, v >> 16), put16(at + 2, v & 0xffff); };
  put16(0, 0x0010);
  const char id[12] = {'A', 'S', 'C', '-', 'E', '1', '.', '1', '7', 0, 0, 0};
  memcpy(&p[4], id, 12);
  put16(16, static_cast<uint16_t>(0x7000 | (n - 16)));
  put32(18, 4);
  for (int i = 0; i < 16; i++) p[22 + i] = static_cast<uint8_t>(cidByte + i);
  put16(38, static_cast<uint16_t>(0x7000 | (n - 38)));
  put32(40, 2);
  strcpy(reinterpret_cast<char *>(&p[44]), "Onyx");
  p[108] = priority;
  p[111] = seq;
  p[112] = options;
  put16(113, universe);
  put16(115, static_cast<uint16_t>(0x7000 | (n - 115)));
  p[117] = 0x02;
  p[118] = 0xa1;
  put16(119, 0);
  put16(121, 1);
  put16(123, static_cast<uint16_t>(slots.size() + 1));
  p[125] = 0;
  memcpy(&p[126], slots.data(), slots.size());
  return p;
}

static std::vector<uint8_t> artDmx(uint16_t portAddress, const std::vector<uint8_t> &slots) {
  std::vector<uint8_t> p(18 + slots.size(), 0);
  memcpy(&p[0], "Art-Net", 8);
  p[8] = 0x00, p[9] = 0x50;  // OpDmx, little-endian
  p[10] = 0, p[11] = 14;     // protocol version
  p[12] = 1;                 // sequence
  p[14] = portAddress & 0xff, p[15] = (portAddress >> 8) & 0x7f;
  p[16] = static_cast<uint8_t>(slots.size() >> 8), p[17] = slots.size() & 0xff;
  memcpy(&p[18], slots.data(), slots.size());
  return p;
}

struct NodeRig {
  FakeClock clock;
  FakeDriver drv;
  NodeCore node{drv, clock};
  NodeConfig cfg;
  uint8_t ip[4] = {10, 0, 0, 5};
  uint8_t reply[artnet::kPollReplySize];
  NodeRig() {
    cfg.universe = 2;
    cfg.aputureSpeed = cfg.bulbSpeed = 0;  // as set, so values are exact (test_speed_steps has the steps)
    addLight(cfg, 1);  // channels 1-5
    addLight(cfg, 2);  // 6-10
    node.applyConfig(cfg);
    node.merger().config().crossfadeMs = 0;  // snap, so values are exact
  }
  void sacnFrame(std::vector<uint8_t> slots, uint8_t seq, uint16_t universe = 2, uint8_t prio = 100) {
    auto p = e131(universe, prio, seq, slots);
    node.onUdp(5568, p.data(), p.size(), ip, reply, sizeof(reply));
  }
  void run(uint32_t ms) {
    for (uint32_t i = 0; i < ms; i += 10) {
      node.tick();
      clock.ms += 10;
    }
  }
};

void test_nothing_sent_before_any_source() {
  NodeRig r;
  r.run(5000);
  TEST_ASSERT_EQUAL(0, r.drv.sets.size());  // power-up with no source: bulbs left as they are
}

void test_sacn_drives_lights() {
  NodeRig r;
  std::vector<uint8_t> s(512, 0);
  s[0] = 255, s[1] = 255;            // light 1: full red
  s[5] = 128, s[8] = 255;            // light 2: half blue
  r.sacnFrame(s, 1);
  r.run(20);
  const FixtureValues *a = r.drv.last(1), *b = r.drv.last(2);
  TEST_ASSERT_NOT_NULL(a);
  TEST_ASSERT_NOT_NULL(b);
  TEST_ASSERT_EQUAL(255, a->dim);
  TEST_ASSERT_EQUAL(255, a->r);
  TEST_ASSERT_EQUAL(128, b->dim);
  TEST_ASSERT_EQUAL(255, b->b);
  TEST_ASSERT_TRUE(r.node.receiving());
  TEST_ASSERT_EQUAL(1, r.node.stats().sacnPackets);

  // the same frame again: nothing new goes to the driver
  const size_t n = r.drv.sets.size();
  r.sacnFrame(s, 2);
  r.run(20);
  TEST_ASSERT_EQUAL(n, r.drv.sets.size());
}

// A-147: values dropped from the driver's queue before they went out (clearQueue: a test start, a
// console 'stop') reach the lights after all: NodeCore sends every value again. A light kept the
// step before until its value changed.
void test_values_cleared_from_the_queue_still_go_out() {
  FakeClock clock;
  FakeAdvertiser adv;
  adv.clock = &clock;
  BrMeshDriver drv(adv, clock);
  drv.begin();
  const uint8_t key[4] = {1, 2, 3, 4};
  drv.setMeshKey(key);
  NodeCore node(drv, clock);
  NodeConfig cfg;
  cfg.universe = 2;
  cfg.aputureSpeed = cfg.bulbSpeed = 0;
  addLight(cfg, 1);
  addLight(cfg, 2);
  node.applyConfig(cfg);
  node.merger().config().crossfadeMs = 0;
  std::vector<uint8_t> s(512, 0);
  s[0] = 255, s[1] = 255, s[5] = 128, s[8] = 255;
  uint8_t ip[4] = {10, 0, 0, 5}, reply[artnet::kPollReplySize];
  auto p = e131(2, 100, 1, s);
  node.onUdp(5568, p.data(), p.size(), ip, reply, sizeof(reply));
  for (int i = 0; i < 3; i++) node.tick(), clock.ms += 10;
  TEST_ASSERT_TRUE(drv.isPending(1) && drv.isPending(2));
  drv.clearQueue();  // before either went out
  for (int i = 0; i < 300; i++) {
    node.tick();
    drv.tick();
    clock.ms++;
  }
  LightCommand a, b;
  TEST_ASSERT_TRUE(drv.lastSent(1, a));
  TEST_ASSERT_TRUE(drv.lastSent(2, b));
  TEST_ASSERT_TRUE(a == mapBrMesh5ch(FixtureValues{255, 255, 0, 0, 0}, WhiteSource::Auto, RgbWhite{}));
  TEST_ASSERT_TRUE(b == mapBrMesh5ch(FixtureValues{128, 0, 0, 255, 0}, WhiteSource::Auto, RgbWhite{}));
  // O-19: a light taken back from another node goes out again though its value didn't change
  const size_t n = adv.started.size();
  node.setSends(2, false);
  for (int i = 0; i < 100; i++) node.tick(), drv.tick(), clock.ms++;
  node.setSends(2, true);
  for (int i = 0; i < 100; i++) node.tick(), drv.tick(), clock.ms++;
  TEST_ASSERT_EQUAL(n + 1, adv.started.size());
}

// Cluster: a light another node sends to isn't sent from here; remote mode sends the leader's
// values; console input for our universe goes to the tap, and injected input merges as our own
void test_cluster_sends_remote_and_tap() {
  NodeRig r;
  int taps = 0;
  r.node.inputTap = [&](const SourceId &, SourceKind k, const char *, uint8_t prio, const uint8_t *, size_t n) {
    taps++;
    TEST_ASSERT_TRUE(k == SourceKind::Sacn);
    TEST_ASSERT_EQUAL(100, prio);
    TEST_ASSERT_EQUAL(512, n);
  };
  std::vector<uint8_t> s(512, 0);
  s[0] = 255, s[1] = 255, s[5] = 200, s[6] = 255;
  r.node.setSends(2, false);
  r.sacnFrame(s, 1);
  r.sacnFrame(s, 2, 3);  // another universe: not tapped
  r.run(20);
  TEST_ASSERT_EQUAL(1, taps);
  TEST_ASSERT_NOT_NULL(r.drv.last(1));
  TEST_ASSERT_NULL(r.drv.last(2));
  // sending to it again: it gets its value at once
  r.node.setSends(2, true);
  r.run(20);
  TEST_ASSERT_NOT_NULL(r.drv.last(2));
  TEST_ASSERT_EQUAL(200, r.drv.last(2)->dim);
  // remote: the leader's values, not our own merge, and nothing before the first one
  r.node.setRemote(true);
  r.drv.sets.clear();
  r.run(20);
  TEST_ASSERT_EQUAL(0, r.drv.sets.size());
  FixtureValues v;
  v.dim = 77, v.b = 9;
  r.node.setRemoteValue(1, v);
  r.run(20);
  TEST_ASSERT_EQUAL(1, r.drv.sets.size());
  TEST_ASSERT_EQUAL(77, r.drv.last(1)->dim);
  TEST_ASSERT_EQUAL(9, r.drv.last(1)->b);
  r.run(20);
  TEST_ASSERT_EQUAL(1, r.drv.sets.size());  // unchanged: not sent again
  // back to our own merge; injected console input counts as received on our universe
  r.node.setRemote(false);
  std::vector<uint8_t> t(10, 0);
  t[0] = 10, t[3] = 255;
  r.node.injectUniverse(SourceId::fixed(42), SourceKind::Sacn, "member: Onyx", 150, t.data(), t.size());
  r.run(20);
  TEST_ASSERT_EQUAL(10, r.drv.last(1)->dim);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->b);
}

void test_other_universe_and_out_of_order_ignored() {
  NodeRig r;
  std::vector<uint8_t> s(512, 0);
  s[0] = 255, s[1] = 255;
  r.sacnFrame(s, 1, 3);  // not our universe
  r.run(20);
  TEST_ASSERT_EQUAL(0, r.drv.sets.size());
  TEST_ASSERT_EQUAL(1, r.node.stats().otherUniverse);

  r.sacnFrame(s, 50);
  r.run(20);
  s[1] = 0, s[2] = 255;   // green, but an old sequence number
  r.sacnFrame(s, 45);
  r.run(20);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->r);
  TEST_ASSERT_EQUAL(1, r.node.stats().outOfOrder);
}

// A-129: a console silent past the timeout is heard again whatever its sequence; a terminated
// stream starts afresh too
void test_a_console_back_after_silence_is_heard() {
  NodeRig r;
  std::vector<uint8_t> s(512, 0);
  s[0] = 255, s[1] = 255;
  r.sacnFrame(s, 100);
  r.run(20);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->r);
  r.run(3000);  // gone quiet (it restarted)
  s[1] = 0, s[2] = 255;
  r.sacnFrame(s, 90);  // behind what it last sent
  r.run(20);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->g);
  TEST_ASSERT_EQUAL(0, r.node.stats().outOfOrder);
  // terminated, then straight back with a lower number
  auto end = e131(2, 100, 91, s, 0xA0, 0x40);
  r.node.onUdp(5568, end.data(), end.size(), r.ip, r.reply, sizeof(r.reply));
  s[2] = 0, s[3] = 255;
  r.sacnFrame(s, 80);
  r.run(20);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->b);
  TEST_ASSERT_EQUAL(0, r.node.stats().outOfOrder);
  // still refused while it keeps sending
  s[3] = 0, s[4] = 255;
  r.sacnFrame(s, 70);
  r.run(20);
  TEST_ASSERT_EQUAL(1, r.node.stats().outOfOrder);
}

// A-127: a sender with a blank Source Name drives the lights (its name was the test)
void test_a_source_with_no_name_drives_the_lights() {
  NodeRig r;
  std::vector<uint8_t> s(512, 0);
  s[0] = 200, s[4] = 255;
  auto p = e131(2, 100, 1, s);
  memset(&p[44], 0, 64);
  r.node.onUdp(5568, p.data(), p.size(), r.ip, r.reply, sizeof(r.reply));
  r.run(20);
  TEST_ASSERT_TRUE(r.drv.last(1) != nullptr);
  TEST_ASSERT_EQUAL(200, r.drv.last(1)->dim);
}

// A-71: a light the last leader put to sleep stays asleep when this member leads, the console's
// level still live; a new look wakes it. A light it left lit isn't held.
void test_a_sleep_kept_over_a_hand_over() {
  NodeRig r;
  std::vector<uint8_t> s(512, 0);
  s[0] = 200, s[3] = 255;  // light 1: blue at 200
  s[5] = 180, s[6] = 255;  // light 2: red at 180
  r.node.setRemote(true);
  r.sacnFrame(s, 1);
  FixtureValues held, lit;  // the leader's output: light 1 held at 0 under its look
  held.b = 255;
  lit.dim = 180, lit.r = 255;
  r.node.setRemoteValue(1, held);
  r.node.setRemoteFire(1, 0x83);  // its last fire was a sleep
  r.node.setRemoteValue(2, lit);
  r.node.setRemoteFire(2, 0x02);
  r.run(20);
  TEST_ASSERT_EQUAL(0, r.drv.last(1)->dim);
  const size_t before = r.drv.sets.size();
  r.node.setRemote(false);  // the leader went quiet: this node leads
  for (uint8_t q = 2; q < 50; q++) {
    r.sacnFrame(s, q);
    r.run(100);
  }
  TEST_ASSERT_TRUE(r.node.asleep(1));
  TEST_ASSERT_FALSE(r.node.asleep(2));
  for (size_t k = before; k < r.drv.sets.size(); k++)
    if (r.drv.sets[k].first == 1) TEST_ASSERT_EQUAL(0, r.drv.sets[k].second.dim);
  TEST_ASSERT_EQUAL(180, r.drv.last(2)->dim);
  s[0] = 150;  // a new look
  r.sacnFrame(s, 60);
  r.run(20);
  TEST_ASSERT_FALSE(r.node.asleep(1));
  TEST_ASSERT_EQUAL(150, r.drv.last(1)->dim);
}

void test_hold_last_look_when_source_stops() {
  NodeRig r;
  std::vector<uint8_t> s(512, 0);
  s[0] = 200, s[1] = 255;
  r.sacnFrame(s, 1);
  r.run(20);
  const size_t n = r.drv.sets.size();
  r.run(10000);  // console gone
  TEST_ASSERT_EQUAL(n, r.drv.sets.size());
  TEST_ASSERT_EQUAL(200, r.drv.last(1)->dim);
  TEST_ASSERT_FALSE(r.node.receiving());
}

void test_artnet_dmx_and_poll() {
  NodeRig r;
  std::vector<uint8_t> s(512, 0);
  s[5] = 255, s[7] = 255;  // light 2 green
  auto p = artDmx(1, s);   // port-address 1 = universe 2
  r.node.onUdp(6454, p.data(), p.size(), r.ip, r.reply, sizeof(r.reply));
  r.run(20);
  TEST_ASSERT_NOT_NULL(r.drv.last(2));
  TEST_ASSERT_EQUAL(255, r.drv.last(2)->g);

  uint8_t poll[14] = {'A', 'r', 't', '-', 'N', 'e', 't', 0, 0x00, 0x20, 0, 14, 0, 0};
  const uint8_t mac[6] = {1, 2, 3, 4, 5, 6};
  r.node.setNetInfo(r.ip, mac, true, "aethernode-1");
  const size_t n = r.node.onUdp(6454, poll, sizeof(poll), r.ip, r.reply, sizeof(r.reply));
  TEST_ASSERT_EQUAL(artnet::kPollReplySize, n);
  TEST_ASSERT_EQUAL(0x00, r.reply[8]);
  TEST_ASSERT_EQUAL(0x21, r.reply[9]);
  TEST_ASSERT_EQUAL(10, r.reply[10]);  // our IP
  TEST_ASSERT_EQUAL_STRING("aethernode-1", reinterpret_cast<const char *>(&r.reply[26]));
}

void test_artnet_disabled() {
  NodeRig r;
  r.cfg.artnet = false;
  r.node.applyConfig(r.cfg);
  std::vector<uint8_t> s(512, 255);
  auto p = artDmx(1, s);
  r.node.onUdp(6454, p.data(), p.size(), r.ip, r.reply, sizeof(r.reply));
  r.run(20);
  TEST_ASSERT_EQUAL(0, r.drv.sets.size());
}

void test_identify_overrides_then_releases() {
  NodeRig r;
  std::vector<uint8_t> s(512, 0);
  s[0] = 255, s[1] = 255;
  r.sacnFrame(s, 1);
  r.run(20);
  TEST_ASSERT_TRUE(r.node.identify(1, 1000));
  r.run(20);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->w);
  TEST_ASSERT_EQUAL(0, r.drv.last(1)->r);
  for (int i = 0; i < 12; i++) {  // console keeps sending while we identify
    r.sacnFrame(s, static_cast<uint8_t>(2 + i));
    r.run(100);
  }
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->r);  // back to the console's look
  TEST_ASSERT_FALSE(r.node.identify(99, 1000));
}

void test_identify_keeps_a_park() {
  // Flash on a parked light shows white, then the park comes back (it used to unpark it)
  NodeRig r;
  FixtureValues red;
  red.dim = 255, red.r = 255;
  TEST_ASSERT_TRUE(r.node.park(1, red));
  r.run(20);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->r);
  r.node.identify(1, 500);
  r.run(20);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->w);
  TEST_ASSERT_EQUAL(0, r.drv.last(1)->r);
  TEST_ASSERT_TRUE(r.node.merger().parked(0));  // still parked underneath
  r.run(260);
  TEST_ASSERT_EQUAL(0, r.drv.last(1)->dim);  // identify flashes: off for its second 250 ms
  r.run(600);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->r);
  TEST_ASSERT_EQUAL(0, r.drv.last(1)->w);
}

void test_blink_test_alternates_then_stops() {
  NodeRig r;
  TEST_ASSERT_TRUE(r.node.blinkTest(1, 5, 1000));  // 100 ms on, 100 ms off
  TEST_ASSERT_FALSE(r.node.blinkTest(1, 0, 1000));
  TEST_ASSERT_TRUE(r.node.blinkTest(1, 5, 1000));
  r.run(50);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->dim);
  r.run(100);
  TEST_ASSERT_EQUAL(0, r.drv.last(1)->dim);
  r.run(100);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->dim);
  TEST_ASSERT_TRUE(r.node.blinkTesting());
  r.run(1000);
  TEST_ASSERT_FALSE(r.node.blinkTesting());
}

void test_patch_edit_keeps_state() {
  NodeRig r;
  std::vector<uint8_t> s(512, 0);
  s[0] = 255, s[1] = 255;
  r.sacnFrame(s, 1);
  r.run(20);
  const size_t n = r.drv.sets.size();
  addLight(r.cfg, 5);  // a newly paired light
  r.node.applyConfig(r.cfg);
  r.node.merger().config().crossfadeMs = 0;
  r.run(20);
  // lights 1 and 2 aren't resent just because the patch changed
  size_t resent = 0;
  for (size_t i = n; i < r.drv.sets.size(); i++)
    if (r.drv.sets[i].first != 5) resent++;
  TEST_ASSERT_EQUAL(0, resent);
}

void test_removing_a_light_doesnt_shift_held_looks() {
  NodeRig r;
  addLight(r.cfg, 3);  // 11-15
  r.node.applyConfig(r.cfg);
  std::vector<uint8_t> s(512, 0);
  s[0] = 255, s[1] = 255;    // light 1 red
  s[5] = 255, s[7] = 255;    // light 2 green
  s[10] = 255, s[13] = 255;  // light 3 blue
  r.sacnFrame(s, 1);
  r.run(20);
  r.run(5000);  // console gone: holding the last look
  const size_t n = r.drv.sets.size();
  removeLight(r.cfg, 2);
  r.node.applyConfig(r.cfg);
  r.run(1000);
  TEST_ASSERT_EQUAL(n, r.drv.sets.size());  // light 3 isn't sent light 2's held green
}

void test_group_masters_scale_their_lights() {
  NodeRig r;
  std::string err;
  TEST_ASSERT_TRUE(applyConfigJson(R"({"groups":[{"id":1,"name":"A","lights":[1]},{"id":2,"name":"B","lights":[1,2]}]})", r.cfg, err));
  r.node.applyConfig(r.cfg);
  FixtureValues full;
  full.dim = 255, full.w = 255;
  r.node.park(1, full);
  r.node.park(2, full);
  r.run(20);
  TEST_ASSERT_TRUE(r.node.setGroupMaster(1, 128));
  r.run(20);
  TEST_ASSERT_EQUAL(128, r.drv.last(1)->dim);
  TEST_ASSERT_EQUAL(255, r.drv.last(2)->dim);
  TEST_ASSERT_TRUE(r.node.setGroupMaster(2, 128));
  r.run(20);
  TEST_ASSERT_EQUAL(64, r.drv.last(1)->dim);  // in both groups: 128 x 128
  TEST_ASSERT_EQUAL(128, r.drv.last(2)->dim);
  TEST_ASSERT_EQUAL(128, r.node.groupMaster(2));
  TEST_ASSERT_FALSE(r.node.setGroupMaster(9, 0));
  // Deleting a group drops its master
  TEST_ASSERT_TRUE(applyConfigJson(R"({"groups":[{"id":1,"name":"A","lights":[1]}]})", r.cfg, err));
  r.node.applyConfig(r.cfg);
  r.run(20);
  TEST_ASSERT_EQUAL(255, r.drv.last(2)->dim);
  TEST_ASSERT_EQUAL(128, r.drv.last(1)->dim);
}

// Fire: asked here, the light fires after the tick's values and its count goes up (never 0);
// a member fires on a change of the leader's count, not on the first one it hears
static void test_fire_counts() {
  FakeClock clock;
  FakeDriver drv;
  NodeCore node(drv, clock);
  NodeConfig cfg;
  addLight(cfg, 1);
  addLight(cfg, 2);
  node.applyConfig(cfg);
  node.fire(1);
  TEST_ASSERT_EQUAL(0, drv.fires.size());  // not before the tick
  node.tick();
  TEST_ASSERT_EQUAL(1, drv.fires.size());
  TEST_ASSERT_EQUAL(1, drv.fires[0]);
  TEST_ASSERT_EQUAL(1, node.fireCount(1));
  TEST_ASSERT_EQUAL(0, node.fireCount(2));
  node.tick();
  TEST_ASSERT_EQUAL(1, drv.fires.size());  // once
  for (int k = 0; k < 126; k++) node.fire(1), node.tick();
  TEST_ASSERT_EQUAL(127, node.fireCount(1));
  node.fire(1), node.tick();
  TEST_ASSERT_EQUAL(1, node.fireCount(1));  // wraps past 0
  // Another node sends to it: the count still goes up, nothing fires here
  node.setSends(2, false);
  const size_t f = drv.fires.size();
  node.fire(2), node.tick();
  TEST_ASSERT_EQUAL(f, drv.fires.size());
  TEST_ASSERT_EQUAL(1, node.fireCount(2));
  node.setSends(2, true);
  // A member: the first count is noted, a change fires, the same count again doesn't
  node.setRemote(true);
  node.setRemoteFire(1, 7), node.tick();
  TEST_ASSERT_EQUAL(f, drv.fires.size());
  node.setRemoteFire(1, 8), node.tick();
  TEST_ASSERT_EQUAL(f + 1, drv.fires.size());
  node.setRemoteFire(1, 8), node.tick();
  TEST_ASSERT_EQUAL(f + 1, drv.fires.size());
  node.setRemoteFire(1, 0), node.tick();  // never fired there
  TEST_ASSERT_EQUAL(f + 1, drv.fires.size());
  // The leader's first fire: 0 (never) heard, then 1, fires
  node.forgetFires();
  node.setRemoteFire(2, 0), node.tick();
  node.setRemoteFire(2, 1), node.tick();
  TEST_ASSERT_EQUAL(f + 2, drv.fires.size());
  TEST_ASSERT_EQUAL(2, drv.fires.back());
  // A new leader: its counts are noted first
  node.forgetFires();
  node.setRemoteFire(1, 2), node.tick();
  TEST_ASSERT_EQUAL(f + 2, drv.fires.size());
  node.setRemoteFire(1, 3), node.tick();
  TEST_ASSERT_EQUAL(f + 3, drv.fires.size());
}

// Speed: a jump is followed in 1% steps at the light's speed, and down; 0 = as set; a sleep waits
// for 0; blank takes its type's default
static void test_speed_steps() {
  NodeRig r;
  r.cfg.fixtures[0].speed = 10;  // light 1: 10%/s, a step each 100 ms; light 2 the default, 0
  r.node.applyConfig(r.cfg);
  TEST_ASSERT_EQUAL(10, r.node.speed(1));
  TEST_ASSERT_EQUAL(0, r.node.speed(2));
  FixtureValues full;
  full.dim = 255, full.w = 255;
  r.node.park(1, full);
  r.node.park(2, full);
  r.run(20);
  TEST_ASSERT_EQUAL(255, r.drv.last(2)->dim);
  TEST_ASSERT_TRUE(r.drv.last(1)->dim <= 6);
  r.run(5000);
  const uint8_t mid = r.drv.last(1)->dim;
  TEST_ASSERT_TRUE(mid >= 120 && mid <= 140);
  r.run(6000);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->dim);
  int prev = -1;
  size_t steps = 0;
  for (const auto &e : r.drv.sets) {
    if (e.first != 1) continue;
    TEST_ASSERT_TRUE(e.second.dim > prev);
    TEST_ASSERT_TRUE(prev < 0 || e.second.dim - prev <= 3);  // 1% = 2 or 3 of 255
    TEST_ASSERT_EQUAL(255, e.second.w);
    prev = e.second.dim;
    steps++;
  }
  TEST_ASSERT_TRUE(steps >= 98 && steps <= 101);
  // down to 0, then asleep: the sleep waits for it
  FixtureValues dark;
  dark.w = 255;
  r.node.park(1, dark);
  r.node.sleep(1);
  r.run(3000);
  TEST_ASSERT_EQUAL(0, r.drv.sleeps.size());
  TEST_ASSERT_TRUE(r.drv.last(1)->dim > 150);
  r.run(9000);
  TEST_ASSERT_EQUAL(0, r.drv.last(1)->dim);
  TEST_ASSERT_EQUAL(1, r.drv.sleeps.size());
  TEST_ASSERT_EQUAL(1, r.drv.sleeps[0]);
  // light 2 is as set: its sleep goes as soon as it is at 0
  r.node.sleep(2);
  r.node.park(2, dark);
  r.run(20);
  TEST_ASSERT_EQUAL(2, r.drv.sleeps.size());
  // blank: its type's default
  r.cfg.fixtures[0].speed = 255;
  r.cfg.bulbSpeed = 50;
  r.node.applyConfig(r.cfg);
  TEST_ASSERT_EQUAL(50, r.node.speed(1));
  TEST_ASSERT_EQUAL(50, r.node.speed(2));
  std::string err;
  TEST_ASSERT_TRUE(applyConfigJson(R"({"bulbSpeed":30,"fixtures":[{"id":1,"address":1,"speed":40},{"id":2,"address":6}]})", r.cfg, err));
  TEST_ASSERT_EQUAL(40, r.cfg.fixtures[0].speed);
  TEST_ASSERT_EQUAL(255, r.cfg.fixtures[1].speed);
  TEST_ASSERT_EQUAL(30, r.cfg.bulbSpeed);
  TEST_ASSERT_FALSE(applyConfigJson(R"({"fixtures":[{"id":1,"address":1,"speed":150}]})", r.cfg, err));
}

// Colour glides too, all channels together: red to blue at 10%/s passes through purple, each
// step at most 1% on any channel; from dark only the intensity comes up, in the new colour
static void test_speed_colour() {
  NodeRig r;
  r.cfg.fixtures[0].speed = 10;
  r.node.applyConfig(r.cfg);
  FixtureValues red, blue;
  red.dim = 255, red.r = 255;
  blue.dim = 255, blue.b = 255;
  r.node.park(1, red);
  r.run(20);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->r);  // from dark: red at once, the intensity comes up
  TEST_ASSERT_TRUE(r.drv.last(1)->dim <= 6);
  r.run(12000);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->dim);
  const size_t n = r.drv.sets.size();
  r.node.park(1, blue);
  r.run(5000);
  const FixtureValues mid = *r.drv.last(1);
  TEST_ASSERT_TRUE(mid.r >= 115 && mid.r <= 140);
  TEST_ASSERT_TRUE(mid.b >= 115 && mid.b <= 140);
  TEST_ASSERT_EQUAL(255, mid.dim);
  r.run(7000);
  TEST_ASSERT_EQUAL(0, r.drv.last(1)->r);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->b);
  int pr = 255, pb = 0;
  for (size_t k = n; k < r.drv.sets.size(); k++) {
    if (r.drv.sets[k].first != 1) continue;
    const FixtureValues &e = r.drv.sets[k].second;
    TEST_ASSERT_TRUE(e.r <= pr && pr - e.r <= 3);
    TEST_ASSERT_TRUE(e.b >= pb && e.b - pb <= 3);
    pr = e.r, pb = e.b;
  }
}

// Sleep goes as a fire does, its count's top bit set: here the driver sleeps; a member sleeps
// on a count with it, fires on one without
static void test_sleep_counts() {
  FakeClock clock;
  FakeDriver drv;
  NodeCore node(drv, clock);
  NodeConfig cfg;
  addLight(cfg, 1);
  node.applyConfig(cfg);
  node.sleep(1), node.tick();
  TEST_ASSERT_EQUAL(1, drv.sleeps.size());
  TEST_ASSERT_EQUAL(0, drv.fires.size());
  TEST_ASSERT_EQUAL_HEX8(0x81, node.fireCount(1));
  node.fire(1), node.tick();
  TEST_ASSERT_EQUAL(1, drv.fires.size());
  TEST_ASSERT_EQUAL_HEX8(0x02, node.fireCount(1));
  node.setRemote(true);
  node.setRemoteFire(1, 0x05), node.tick();  // noted
  node.setRemoteFire(1, 0x86), node.tick();
  TEST_ASSERT_EQUAL(2, drv.sleeps.size());
  node.setRemoteFire(1, 0x07), node.tick();
  TEST_ASSERT_EQUAL(2, drv.fires.size());
  TEST_ASSERT_EQUAL(2, drv.sleeps.size());
}

// The speed slows the look, not what goes over it: blackout and the grand master act at once,
// and a member sends the leader's values (already glided) as they come
static void test_speed_masters_at_once() {
  NodeRig r;
  r.cfg.fixtures[0].speed = 10;
  r.node.applyConfig(r.cfg);
  FixtureValues full;
  full.dim = 255, full.w = 255;
  r.node.park(1, full);
  r.run(12000);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->dim);
  r.node.merger().setBlackout(true);
  r.run(20);
  TEST_ASSERT_EQUAL(0, r.drv.last(1)->dim);
  r.node.merger().setBlackout(false);
  r.run(20);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->dim);
  r.node.merger().setGrandMaster(128);
  r.run(20);
  TEST_ASSERT_EQUAL(128, r.drv.last(1)->dim);
  r.node.merger().setGrandMaster(255);
  r.run(20);
  TEST_ASSERT_EQUAL(255, r.node.output(0).dim);
  r.node.setRemote(true);
  FixtureValues half;
  half.dim = 128, half.w = 255;
  r.node.setRemoteValue(1, half);
  r.run(20);
  TEST_ASSERT_EQUAL(128, r.drv.last(1)->dim);
}

// Sleep on its own: the light glides to 0 at its speed, then sleeps; a new look first calls it off
static void test_sleep_glides_down() {
  NodeRig r;
  r.cfg.fixtures[0].speed = 10;
  r.node.applyConfig(r.cfg);
  FixtureValues full;
  full.dim = 255, full.w = 255;
  r.node.park(1, full);
  r.run(12000);
  r.node.sleep(1);
  r.run(3000);
  TEST_ASSERT_EQUAL(0, r.drv.sleeps.size());
  TEST_ASSERT_TRUE(r.drv.last(1)->dim > 150 && r.drv.last(1)->dim < 255);
  r.run(9000);
  TEST_ASSERT_EQUAL(0, r.drv.last(1)->dim);
  TEST_ASSERT_EQUAL(1, r.drv.sleeps.size());
  r.run(2000);  // held at 0 while its look is the same
  TEST_ASSERT_EQUAL(0, r.drv.last(1)->dim);
  FixtureValues half;
  half.dim = 128, half.w = 255;
  r.node.park(1, half);  // wakes it
  r.run(8000);
  TEST_ASSERT_EQUAL(128, r.drv.last(1)->dim);
  // called off: a new lit look before it reaches 0
  r.node.sleep(1);
  r.run(2000);
  r.node.park(1, full);
  r.run(15000);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->dim);
  TEST_ASSERT_EQUAL(1, r.drv.sleeps.size());
}

// A-74: removing a light moves nothing onto its neighbour: a park stays on its own light
static void test_removing_a_light_keeps_parks_on_their_lights() {
  NodeRig r;
  addLight(r.cfg, 3);
  r.node.applyConfig(r.cfg);
  FixtureValues off;
  off.w = 255;  // parked off
  TEST_ASSERT_TRUE(r.node.park(2, off));
  r.run(20);
  TEST_ASSERT_TRUE(removeLight(r.cfg, 1));
  r.node.applyConfig(r.cfg);
  r.run(20);
  TEST_ASSERT_TRUE(r.node.merger().parked(static_cast<size_t>(r.node.patch().indexOfLight(2))));
  TEST_ASSERT_FALSE(r.node.merger().parked(static_cast<size_t>(r.node.patch().indexOfLight(3))));
}

// A-68: a settings change while a light is flashing doesn't leave it white: the Flash ends on time
static void test_flash_ends_after_a_settings_change() {
  NodeRig r;
  std::vector<uint8_t> s(512, 0);
  s[0] = 10, s[1] = 255;  // light 1: dim red
  r.sacnFrame(s, 1);
  r.run(20);
  TEST_ASSERT_TRUE(r.node.identify(1, 5000, false));
  r.run(20);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->w);
  r.node.applyConfig(r.cfg);  // a setting saved meanwhile
  for (int i = 0; i < 60; i++) {
    r.sacnFrame(s, static_cast<uint8_t>(2 + i));
    r.run(100);
  }
  TEST_ASSERT_EQUAL(10, r.drv.last(1)->dim);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->r);
  TEST_ASSERT_EQUAL(0, r.drv.last(1)->w);
}

// A-69: a held light still takes Blackout after a settings change, and Blackout darkens the bulbs
// at power-up too, before any source
static void test_blackout_reaches_held_lights_after_a_settings_change() {
  NodeRig r;
  std::vector<uint8_t> s(512, 0);
  s[0] = 255, s[1] = 255;
  r.sacnFrame(s, 1);
  r.run(20);
  r.run(5000);  // the console is gone: the light holds its look
  r.node.applyConfig(r.cfg);
  r.node.merger().setBlackout(true);
  r.run(20);
  TEST_ASSERT_EQUAL(0, r.drv.last(1)->dim);
  r.node.merger().setBlackout(false);
  r.run(20);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->dim);  // and back to the held look

  NodeRig b;
  b.node.merger().setBlackout(true);
  b.run(20);
  TEST_ASSERT_NOT_NULL(b.drv.last(1));
  TEST_ASSERT_EQUAL(0, b.drv.last(1)->dim);
  const size_t n = b.drv.sets.size();
  b.node.merger().setBlackout(false);
  b.run(1000);
  TEST_ASSERT_EQUAL(n, b.drv.sets.size());  // with Blackout off, still nothing until a source
}

// A-70: a sleep called off before it happens is not left armed. Here: a new look in the same
// tick as the sleep; on a member: the leader's level going up again.
static void test_a_called_off_sleep_stays_off() {
  NodeRig r;
  FixtureValues full, half, off;
  full.dim = 255, full.w = 255;
  half.dim = 128, half.w = 255;
  off.w = 255;
  r.node.park(1, full);
  r.run(20);
  r.node.sleep(1);
  r.node.park(1, half);  // called off before the node had a tick
  r.run(20);
  TEST_ASSERT_EQUAL(128, r.drv.last(1)->dim);
  r.run(5000);
  r.node.park(1, off);
  r.run(20);
  TEST_ASSERT_EQUAL(0, r.drv.last(1)->dim);
  TEST_ASSERT_EQUAL(0, r.drv.sleeps.size());

  FakeClock clock;
  FakeDriver drv;
  NodeCore node(drv, clock);
  NodeConfig cfg;
  addLight(cfg, 1);
  node.applyConfig(cfg);
  node.setRemote(true);
  FixtureValues v;
  v.w = 255;
  auto level = [&](uint8_t d) {
    v.dim = d;
    node.setRemoteValue(1, v);
    node.tick();
    clock.ms += 10;
  };
  level(128);
  node.setRemoteFire(1, 0x05), node.tick();  // noted
  node.setRemoteFire(1, 0x86);               // a sleep
  level(100);
  level(60);
  level(150);  // the leader called it off: the level goes up again
  level(0);
  TEST_ASSERT_EQUAL(0, drv.sleeps.size());
  level(128);
  node.setRemoteFire(1, 0x87);  // a sleep that goes through
  level(100);
  level(50);
  level(0);
  TEST_ASSERT_EQUAL(1, drv.sleeps.size());
}

// T-18: a node with no lights runs and sends nothing. One with the most lights its settings allow
// gives every one of them its value: 102 five-channel lights fill a universe (SPEC), and with one
// channel each, every light ID there is (255).
static void test_zero_and_most_lights() {
  {
    NodeRig r;
    r.cfg.fixtures.clear();
    r.node.applyConfig(r.cfg);
    TEST_ASSERT_EQUAL(0, r.node.patch().size());
    std::vector<uint8_t> s(512, 255);
    r.sacnFrame(s, 1);
    r.run(100);
    r.node.merger().setBlackout(true);
    r.run(20);
    TEST_ASSERT_EQUAL(0, r.drv.sets.size());
    TEST_ASSERT_EQUAL(1, r.node.stats().sacnPackets);
    TEST_ASSERT_FALSE(r.node.park(1, FixtureValues()));
    TEST_ASSERT_FALSE(r.node.identify(1, 1000));
    TEST_ASSERT_EQUAL(0, r.node.output(0).dim);
  }
  {
    NodeRig r;
    r.cfg.fixtures.clear();
    for (int id = 1; id <= 102; id++) TEST_ASSERT_TRUE(addLight(r.cfg, static_cast<uint8_t>(id)));
    TEST_ASSERT_FALSE(addLight(r.cfg, 103));  // the universe is full
    r.node.applyConfig(r.cfg);
    TEST_ASSERT_EQUAL(102, r.node.patch().size());
    std::vector<uint8_t> s(512, 0);
    for (int k = 0; k < 102; k++) s[5 * k] = static_cast<uint8_t>(k + 1), s[5 * k + 1] = static_cast<uint8_t>(254 - k);
    r.sacnFrame(s, 1);
    r.run(20);
    for (int id = 1; id <= 102; id++) {
      const FixtureValues *v = r.drv.last(static_cast<uint16_t>(id));
      TEST_ASSERT_NOT_NULL(v);
      TEST_ASSERT_EQUAL(id, v->dim);
      TEST_ASSERT_EQUAL(255 - id, v->r);
    }
  }
  {
    NodeRig r;
    r.cfg.fixtures.clear();
    for (int id = 1; id <= 255; id++) {
      FixtureConfig f;
      f.lightId = static_cast<uint8_t>(id);
      f.address = static_cast<uint16_t>(id);
      f.personality = Personality::Ch1;
      r.cfg.fixtures.push_back(f);
    }
    std::string err;
    TEST_ASSERT_TRUE_MESSAGE(validateConfig(r.cfg, err), err.c_str());
    TEST_ASSERT_EQUAL(0, freeLightId(r.cfg));  // every light ID is in use
    r.node.applyConfig(r.cfg);
    TEST_ASSERT_EQUAL(255, r.node.patch().size());
    std::vector<uint8_t> s(512, 0);
    for (int id = 1; id <= 255; id++) s[id - 1] = static_cast<uint8_t>(id);
    r.sacnFrame(s, 1);
    r.run(20);
    for (int id = 1; id <= 255; id++) {
      const FixtureValues *v = r.drv.last(static_cast<uint16_t>(id));
      TEST_ASSERT_NOT_NULL(v);
      TEST_ASSERT_EQUAL(id, v->dim);
      TEST_ASSERT_EQUAL(255, v->r);  // a one-channel light's colour is fixed: white from the RGB
    }
  }
}

// T-25: a glide keeps time in the low 16 bits of the clock (Pace::stepMs). One that runs over
// their wrap (every 65,536 ms) or the clock's own (at 49.7 days) steps as any other: the same
// 98-101 rising steps of 1% as test_speed_steps, none skipped or repeated.
static void test_speed_across_clock_wraps() {
  // 62536: the 16-bit clock wraps 3 s into the glide. 0xFFFFF000: both wrap 4,096 ms in.
  for (uint32_t start : {62536u, 0xFFFFF000u}) {
    NodeRig r;
    r.clock.ms = start;
    r.cfg.fixtures[0].speed = 10;  // light 1: 10%/s, a step each 100 ms
    r.node.applyConfig(r.cfg);
    TEST_ASSERT_EQUAL(10, r.node.speed(1));
    FixtureValues full;
    full.dim = 255, full.w = 255;
    r.node.park(1, full);
    r.run(20);
    TEST_ASSERT_TRUE(r.drv.last(1)->dim <= 6);
    r.run(5000);
    const uint8_t mid = r.drv.last(1)->dim;
    TEST_ASSERT_TRUE(mid >= 120 && mid <= 140);
    r.run(6000);
    TEST_ASSERT_EQUAL(255, r.drv.last(1)->dim);
    int prev = -1;
    size_t steps = 0;
    for (const auto &e : r.drv.sets) {
      if (e.first != 1) continue;
      TEST_ASSERT_TRUE(e.second.dim > prev);
      TEST_ASSERT_TRUE(prev < 0 || e.second.dim - prev <= 3);  // 1% = 2 or 3 of 255
      TEST_ASSERT_EQUAL(255, e.second.w);
      prev = e.second.dim;
      steps++;
    }
    TEST_ASSERT_TRUE(steps >= 98 && steps <= 101);
  }
}

// T-28: a Flash ends on time. The page asks for 5 s unless told otherwise, 0.5-120 s (web.cpp):
// at the last tick before its end the light still shows the Flash, and from the tick at its end
// the console's look, with the console sending all the while.
static void test_identify_releases_on_time() {
  for (uint32_t dur : {500u, 5000u}) {
    NodeRig r;
    std::vector<uint8_t> s(512, 0);
    s[0] = 10, s[1] = 255;  // light 1: dim red
    uint8_t seq = 1;
    r.sacnFrame(s, seq++);
    r.run(20);
    TEST_ASSERT_EQUAL(255, r.drv.last(1)->r);
    const uint32_t t0 = r.clock.ms;
    TEST_ASSERT_TRUE(r.node.identify(1, dur));
    auto runTo = [&](uint32_t ms) {  // ticks every 10 ms up to t0 + ms (not at it), the console every 100
      while (r.clock.ms - t0 < ms) {
        if ((r.clock.ms - t0) % 100 == 0) r.sacnFrame(s, seq++);
        r.node.tick();
        r.clock.ms += 10;
      }
    };
    runTo(dur);  // the last tick 10 ms before the end
    TEST_ASSERT_EQUAL(0, r.drv.last(1)->r);  // the Flash (white, or off between): not the console's red
    runTo(dur + 60);  // ticks at the end and 50 ms after
    TEST_ASSERT_EQUAL(10, r.drv.last(1)->dim);
    TEST_ASSERT_EQUAL(255, r.drv.last(1)->r);
    TEST_ASSERT_EQUAL(0, r.drv.last(1)->w);
  }
}

// Stand-in for AES-GCM: XOR with a stream from the password, salt and IV; the tag over the
// password and the text, so a wrong password or a changed byte is caught
struct FakeBackupCipher : backup::Cipher {
  uint8_t next = 1;
  void random(uint8_t *out, size_t n) override {
    for (size_t i = 0; i < n; i++) out[i] = next = static_cast<uint8_t>(next * 73 + 41);
  }
  static uint8_t stream(const std::string &pw, const uint8_t salt[16], const uint8_t iv[12], size_t i) {
    uint32_t h = 2166136261u;
    for (char c : pw) h = (h ^ static_cast<uint8_t>(c)) * 16777619u;
    for (int k = 0; k < 16; k++) h = (h ^ salt[k]) * 16777619u;
    for (int k = 0; k < 12; k++) h = (h ^ iv[k]) * 16777619u;
    h = (h ^ static_cast<uint32_t>(i)) * 16777619u;
    return static_cast<uint8_t>(h >> 9);
  }
  static void tagOf(const std::string &pw, const uint8_t *plain, size_t n, uint8_t tag[16]) {
    uint32_t h = 7;
    for (char c : pw) h = h * 31 + static_cast<uint8_t>(c);
    for (size_t i = 0; i < n; i++) h = h * 31 + plain[i];
    for (int k = 0; k < 16; k++) tag[k] = static_cast<uint8_t>((h = h * 31 + k) >> 7);
  }
  bool seal(const std::string &pw, const uint8_t salt[16], const uint8_t iv[12], const uint8_t *in, size_t n, uint8_t *out,
            uint8_t tag[16]) override {
    for (size_t i = 0; i < n; i++) out[i] = in[i] ^ stream(pw, salt, iv, i);
    tagOf(pw, in, n, tag);
    return true;
  }
  bool open(const std::string &pw, const uint8_t salt[16], const uint8_t iv[12], const uint8_t *in, size_t n,
            const uint8_t tag[16], uint8_t *out) override {
    for (size_t i = 0; i < n; i++) out[i] = in[i] ^ stream(pw, salt, iv, i);
    uint8_t t[16];
    tagOf(pw, out, n, t);
    return memcmp(t, tag, 16) == 0;
  }
};

// Every field name in a JSON text whose name says it's secret (outside "secrets")
static void secretNamesIn(JsonVariantConst v, std::vector<std::string> &found) {
  if (v.is<JsonObjectConst>()) {
    for (JsonPairConst kv : v.as<JsonObjectConst>()) {
      if (backup::secretName(kv.key().c_str())) found.push_back(kv.key().c_str());
      secretNamesIn(kv.value(), found);
    }
  } else if (v.is<JsonArrayConst>()) {
    for (JsonVariantConst e : v.as<JsonArrayConst>()) secretNamesIn(e, found);
  }
}

// T-04: a backup's readable part held the cluster key, the Sidus keys and each Aputure light's key
// in the clear (a list of six names decided what was secret). Now no field named ...Key, ...Pass
// or ...Token is readable, and a restore puts every one back.
void test_backup_keeps_every_secret_out_of_the_readable_part() {
  NodeConfig c;
  c.hasSidusKeys = true;
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(R"({"fixtures":[{"id":1,"address":1,"name":"A"},)"
                                           R"({"id":3,"address":11,"name":"C","type":"aputure","meshAddr":4,"elements":1,)"
                                           R"("devKey":"0f0e0d0c0b0a09080706050403020100"}]})",
                                           c, err),
                           err.c_str());
  c.wifiSsid = "Venue";
  c.wifiPass = "wifi-secret-1";
  c.apPass = "ap-secret-22";
  c.adminPass = "admin-secret-3";
  c.apiToken = "token-secret-4";
  c.clusterApPass = "cluster-ap-secret-5";
  c.hasMeshKey = true;
  for (int i = 0; i < 4; i++) c.meshKey[i] = static_cast<uint8_t>(0xA1 + i);
  c.clusterName = "Main stage";
  for (int i = 0; i < 16; i++) {
    c.clusterKey[i] = static_cast<uint8_t>(0x10 + i);
    c.sidusNetKey[i] = static_cast<uint8_t>(0x30 + i);
    c.sidusAppKey[i] = static_cast<uint8_t>(0x50 + i);
  }
  Show show;
  FakeBackupCipher cipher;
  const std::string file = backup::make(c, show, "backup-pw", cipher);
  TEST_ASSERT_FALSE(file.empty());

  // The readable part: no secret field, and none of the secrets' text anywhere in the file
  JsonDocument d;
  TEST_ASSERT_TRUE(deserializeJson(d, file) == DeserializationError::Ok);
  std::vector<std::string> found;
  secretNamesIn(d["config"], found);
  secretNamesIn(d["show"], found);
  TEST_ASSERT_EQUAL_MESSAGE(0, found.size(), found.empty() ? "" : found[0].c_str());
  for (const char *s : {"wifi-secret-1", "ap-secret-22", "admin-secret-3", "token-secret-4", "cluster-ap-secret-5",
                        "a1a2a3a4", "101112131415161718191a1b1c1d1e1f", "303132333435363738393a3b3c3d3e3f",
                        "505152535455565758595a5b5c5d5e5f", "0f0e0d0c0b0a09080706050403020100"})
    TEST_ASSERT_TRUE_MESSAGE(file.find(s) == std::string::npos, s);
  TEST_ASSERT_EQUAL_STRING("Venue", d["config"]["wifiSsid"] | "");  // (the rest stays readable)
  TEST_ASSERT_EQUAL(2, d["config"]["fixtures"].size());

  // A restore puts every one back
  NodeConfig r;
  Show rs;
  TEST_ASSERT_TRUE_MESSAGE(backup::read(file, "backup-pw", r, rs, err, cipher), err.c_str());
  TEST_ASSERT_EQUAL_STRING("wifi-secret-1", r.wifiPass.c_str());
  TEST_ASSERT_EQUAL_STRING("ap-secret-22", r.apPass.c_str());
  TEST_ASSERT_EQUAL_STRING("admin-secret-3", r.adminPass.c_str());
  TEST_ASSERT_EQUAL_STRING("token-secret-4", r.apiToken.c_str());
  TEST_ASSERT_EQUAL_STRING("cluster-ap-secret-5", r.clusterApPass.c_str());
  TEST_ASSERT_TRUE(r.hasMeshKey);
  TEST_ASSERT_EQUAL_MEMORY(c.meshKey, r.meshKey, 4);
  TEST_ASSERT_EQUAL_STRING("Main stage", r.clusterName.c_str());
  TEST_ASSERT_EQUAL_MEMORY(c.clusterKey, r.clusterKey, 16);
  TEST_ASSERT_TRUE(r.hasSidusKeys);
  TEST_ASSERT_EQUAL_MEMORY(c.sidusNetKey, r.sidusNetKey, 16);
  TEST_ASSERT_EQUAL_MEMORY(c.sidusAppKey, r.sidusAppKey, 16);
  TEST_ASSERT_EQUAL(2, r.fixtures.size());
  TEST_ASSERT_TRUE(r.fixtures[1].aputure);
  TEST_ASSERT_EQUAL_MEMORY(c.fixtures[1].devKey, r.fixtures[1].devKey, 16);
  // a wrong password: nothing changes
  NodeConfig w;
  TEST_ASSERT_FALSE(backup::read(file, "not-it", w, rs, err, cipher));
  TEST_ASSERT_EQUAL_STRING("wrong backup password", err.c_str());
  TEST_ASSERT_TRUE(w.wifiPass.empty());

  // A backup from before 0.22.2: its secrets flat at the top, the others readable. Still restores.
  JsonDocument old;
  deserializeJson(old, configToJson(c, true));
  JsonDocument oldSec;
  for (const char *k : {"wifiPass", "apPass", "adminPass", "apiToken", "meshKey", "clusterApPass"}) {
    oldSec[k] = old[k];
    old.remove(k);
  }
  std::string secText, cfgText;
  serializeJson(oldSec, secText);
  serializeJson(old, cfgText);
  uint8_t salt[16] = {1}, iv[12] = {2}, tag[16];
  std::vector<uint8_t> enc(secText.size());
  cipher.seal("backup-pw", salt, iv, reinterpret_cast<const uint8_t *>(secText.data()), secText.size(), enc.data(), tag);
  auto hex = [](const uint8_t *b, size_t n) {
    std::string s;
    for (size_t i = 0; i < n; i++) s += "0123456789abcdef"[b[i] >> 4], s += "0123456789abcdef"[b[i] & 15];
    return s;
  };
  const std::string oldFile = std::string(R"({"aethernode":"backup","format":1,"name":"x","config":)") + cfgText +
                              R"(,"show":)" + showToJson(show) + R"(,"secrets":{"salt":")" + hex(salt, 16) + R"(","iv":")" +
                              hex(iv, 12) + R"(","tag":")" + hex(tag, 16) + R"(","data":")" + hex(enc.data(), enc.size()) +
                              R"("}})";
  NodeConfig o;
  TEST_ASSERT_TRUE_MESSAGE(backup::read(oldFile, "backup-pw", o, rs, err, cipher), err.c_str());
  TEST_ASSERT_EQUAL_STRING("wifi-secret-1", o.wifiPass.c_str());
  TEST_ASSERT_EQUAL_MEMORY(c.clusterKey, o.clusterKey, 16);
  TEST_ASSERT_EQUAL_MEMORY(c.fixtures[1].devKey, o.fixtures[1].devKey, 16);
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_config_round_trip_with_secrets);
  RUN_TEST(test_light_edits_change_only_that_light);
  RUN_TEST(test_largest_settings_fit_their_budget);
  RUN_TEST(test_public_json_hides_secrets);
  RUN_TEST(test_blank_secrets_keep_their_value);
  RUN_TEST(test_bad_config_rejected_and_unchanged);
  RUN_TEST(test_old_dmx_lights_dropped);
  RUN_TEST(test_next_free_address_fills_gaps);
  RUN_TEST(test_reset_network_keeps_lights_and_key);
  RUN_TEST(test_button_gestures);
  RUN_TEST(test_nothing_sent_before_any_source);
  RUN_TEST(test_sacn_drives_lights);
  RUN_TEST(test_cluster_sends_remote_and_tap);
  RUN_TEST(test_values_cleared_from_the_queue_still_go_out);
  RUN_TEST(test_other_universe_and_out_of_order_ignored);
  RUN_TEST(test_hold_last_look_when_source_stops);
  RUN_TEST(test_a_sleep_kept_over_a_hand_over);
  RUN_TEST(test_a_console_back_after_silence_is_heard);
  RUN_TEST(test_a_source_with_no_name_drives_the_lights);
  RUN_TEST(test_artnet_dmx_and_poll);
  RUN_TEST(test_artnet_disabled);
  RUN_TEST(test_identify_overrides_then_releases);
  RUN_TEST(test_identify_keeps_a_park);
  RUN_TEST(test_blink_test_alternates_then_stops);
  RUN_TEST(test_patch_edit_keeps_state);
  RUN_TEST(test_removing_a_light_doesnt_shift_held_looks);
  RUN_TEST(test_groups_round_trip_and_follow_lights);
  RUN_TEST(test_group_masters_scale_their_lights);
  RUN_TEST(test_fire_counts);
  RUN_TEST(test_sleep_counts);
  RUN_TEST(test_speed_steps);
  RUN_TEST(test_speed_colour);
  RUN_TEST(test_speed_masters_at_once);
  RUN_TEST(test_sleep_glides_down);
  RUN_TEST(test_removing_a_light_keeps_parks_on_their_lights);
  RUN_TEST(test_flash_ends_after_a_settings_change);
  RUN_TEST(test_blackout_reaches_held_lights_after_a_settings_change);
  RUN_TEST(test_a_called_off_sleep_stays_off);
  RUN_TEST(test_zero_and_most_lights);
  RUN_TEST(test_speed_across_clock_wraps);
  RUN_TEST(test_identify_releases_on_time);
  RUN_TEST(test_backup_keeps_every_secret_out_of_the_readable_part);
  return UNITY_END();
}
