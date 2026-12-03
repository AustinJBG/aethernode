// The limits on how big the settings and the show may grow (aether/capacity.h, 0.32.0): the sizes
// worked out for them are never under the real JSON, the largest settings and show that can be
// made (the most lights, looks, cues and events, every name at its longest) fit the flash, a
// cluster version and the request limits, and anything past them is refused before it's changed,
// with a message for the page. A node already over a limit still loads and can be cut down.
#include <unity.h>

#include <cstring>
#include <string>
#include <vector>

#include "../fakes.h"
#include "aether/capacity.h"
#include "aether/cluster.h"
#include "aether/config.h"
#include "aether/node_core.h"
#include "aether/playback.h"

using namespace aether;
using namespace aether::capacity;

void setUp() {}
void tearDown() {}

struct FakeDriver : OutputDriver {
  bool begin() override { return true; }
  void setFixture(uint16_t, const FixtureValues &) override {}
  void tick() override {}
  DriverStatus status() const override { return DriverStatus(); }
};

// Names at their longest, in the characters that cost the most in JSON
static std::string worstName(char c = '"') { return std::string(32, c); }

// Every setting at its longest, no lights or groups
static NodeConfig longestBase() {
  NodeConfig c;
  c.name = std::string(32, 'n');
  c.wifiSsid = worstName();
  c.wifiPass = c.apPass = c.clusterApPass = std::string(63, '\\');
  c.adminPass = c.apiToken = std::string(64, '"');
  c.tz = std::string(63, '"');
  c.ntp = std::string(63, 't');
  c.staticIp = "192.168.100.200", c.staticMask = "255.255.255.0";
  c.staticGateway = "192.168.100.254", c.staticDns = "192.168.100.253";
  c.otaFeed = "https://" + std::string(240, 'f') + "/x.json";
  c.clusterName = std::string(32, 'c');
  for (int i = 0; i < 16; i++) c.clusterKey[i] = static_cast<uint8_t>(i + 1);
  c.hasMeshKey = c.hasSidusKeys = true;
  c.sidusIv = 2147483647u;  // the largest the settings take (10 digits)
  c.adminPassCleared = true;
  c.apFallbackS = 600;
  for (int a = 1; a <= 255; a++) c.sidusUsed.push_back(static_cast<uint8_t>(a));
  return c;
}

static FixtureConfig longestLight(uint8_t id, uint16_t address) {
  FixtureConfig f;
  f.lightId = id;
  f.address = address;
  f.personality = Personality::Ch1;
  f.name = worstName();
  f.bulb = std::string(32, 'b');
  f.sentBy = 0x1c8f572e6e7cULL;
  f.speed = 40;
  f.aputure = true;
  f.meshAddr = static_cast<uint16_t>(0x100 + id);
  f.kelvin = 10000;
  f.placed = true, f.x = 255, f.y = 255;
  return f;
}

static SceneLight worstSceneLight(uint8_t id) {
  SceneLight l;
  l.lightId = id;
  l.v = FixtureValues{255, 255, 255, 255, 255, 255, 255, 0};
  l.v.setFx(15, 11);
  return l;
}

// ---- the sizes are upper bounds -------------------------------------------------------------------

static void test_json_string() {
  TEST_ASSERT_EQUAL(2, jsonString(""));
  TEST_ASSERT_EQUAL(5, jsonString("abc"));
  TEST_ASSERT_EQUAL(6, jsonString("a\"b"));
  TEST_ASSERT_EQUAL(4, jsonString("\\"));
  TEST_ASSERT_EQUAL(8, jsonString(std::string(1, '\x01')));
}

static void test_settings_bound_covers_the_text() {
  NodeConfig plain;
  TEST_ASSERT_TRUE(settingsBytes(plain) >= configToJson(plain, true).size());

  NodeConfig c = longestBase();
  TEST_ASSERT_TRUE(settingsBytes(c) >= configToJson(c, true).size());
  for (int id = 1; id <= 60; id++) c.fixtures.push_back(longestLight(static_cast<uint8_t>(id), static_cast<uint16_t>(id)));
  for (int g = 1; g <= 8; g++) {
    GroupConfig gr;
    gr.id = static_cast<uint8_t>(g);
    gr.name = worstName('\\');
    for (int id = 1; id <= 60; id++) gr.lights.push_back(static_cast<uint8_t>(id));
    c.groups.push_back(gr);
  }
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(validateConfig(c, err), err.c_str());
  const std::string j = configToJson(c, true);
  TEST_ASSERT_FALSE(j.empty());
  TEST_ASSERT_TRUE(settingsBytes(c) >= j.size());

  // and not far over for an ordinary rig (8 bulbs with short names): the limit isn't spent on air
  NodeConfig small;
  for (int id = 1; id <= 8; id++) {
    addLight(small, static_cast<uint8_t>(id));
    small.fixtures.back().bulb = "4e6c7b77a1a8";
  }
  const size_t real = configToJson(small, true).size();
  TEST_ASSERT_TRUE(settingsBytes(small) >= real);
  TEST_ASSERT_TRUE_MESSAGE(settingsBytes(small) < real * 2, std::to_string(settingsBytes(small)).c_str());
}

static void test_show_bound_covers_the_text() {
  Show s;
  TEST_ASSERT_TRUE(showBytes(s) >= showToJson(s).size());
  s.powerUpScene = 999;
  for (int k = 0; k < 4; k++) {
    Scene sc;
    sc.id = static_cast<uint16_t>(996 + k);
    sc.name = worstName();
    sc.fadeMs = 599900;
    sc.curve = FadeCurve::Linear;
    for (int id = 1; id <= 255; id++) sc.lights.push_back(worstSceneLight(static_cast<uint8_t>(id)));
    s.scenes.push_back(sc);
  }
  // a light with white only, and one with nothing but its level: the shorter forms
  s.scenes[0].lights[0].v = FixtureValues{255, 255, 255, 255, 255, 1, 0, 0};
  s.scenes[0].lights[1].v = FixtureValues{255, 255, 255, 255, 255, 0, 0, 0};
  s.lists.clear();
  for (int l = 1; l <= 8; l++) {
    CueList cl;
    cl.id = static_cast<uint8_t>(l);
    cl.name = worstName('\\');
    for (int q = 0; q < 12; q++) {
      Cue c;
      c.sceneId = 999;
      c.name = worstName();
      c.fadeMs = 599900;
      c.delayMs = 599900;
      c.follow = true;
      c.followMs = 599900;
      cl.cues.push_back(c);
    }
    s.lists.push_back(cl);
  }
  for (int e = 0; e < 32; e++) {
    ScheduleEvent ev;
    ev.name = worstName();
    ev.minute = 1439;
    ev.act = e % 2 ? ScheduleEvent::Do::Look : ScheduleEvent::Do::Cue;
    ev.look = 999;
    ev.fadeMs = 599900;
    ev.list = 8;
    ev.cue = 100;
    s.schedule.push_back(ev);
  }
  const std::string j = showToJson(s);
  TEST_ASSERT_FALSE(j.empty());
  TEST_ASSERT_TRUE_MESSAGE(showBytes(s) >= j.size(), (std::to_string(showBytes(s)) + " < " + std::to_string(j.size())).c_str());
  Show back;
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(showFromJson(j, back, err), err.c_str());
  TEST_ASSERT_EQUAL(showBytes(s), showBytes(back));
}

// ---- the largest there can be fits -----------------------------------------------------------------

// Lights are added one at a time, each as big as a light can be, until the next is refused: then
// the settings, in the cluster's version with the largest show, fit every limit
static void test_most_lights_fit() {
  NodeConfig c = longestBase();
  std::string why;
  int added = 0;
  for (int id = 1; id <= 255; id++) {
    if (!roomForLight(c, Memory(), why)) break;
    c.fixtures.push_back(longestLight(static_cast<uint8_t>(id), static_cast<uint16_t>(id)));
    added++;
  }
  TEST_ASSERT_TRUE(added < 255);  // the limit stops it, not the light IDs
  // 75+ lights even at their longest (76 since 0.33.0: a place on the map is 16 bytes a light;
  // 80 before). A light with a short name, no bulb code and no Aputure fields is less than half that size.
  TEST_ASSERT_TRUE_MESSAGE(added >= 75, std::to_string(added).c_str());
  TEST_ASSERT_TRUE_MESSAGE(why.find("The settings are full") == 0, why.c_str());
  TEST_ASSERT_TRUE(why.find("32 KB") != std::string::npos);
  const std::string j = configToJson(c, true);
  TEST_ASSERT_FALSE(j.empty());
  TEST_ASSERT_TRUE(j.size() <= kSettingsMax);
  NodeConfig back;
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(j, back, err), err.c_str());
  TEST_ASSERT_EQUAL(added, back.fixtures.size());
  char msg[80];
  snprintf(msg, sizeof(msg), "%d lights at their longest: %u bytes of settings", added, static_cast<unsigned>(j.size()));
  TEST_MESSAGE(msg);

  // ordinary bulbs (short names, no Aputure fields) go further
  NodeConfig b;
  int bulbs = 0;
  for (int id = 1; id <= 255; id++) {
    if (!roomForLight(b, Memory(), why)) break;
    FixtureConfig f;
    f.lightId = static_cast<uint8_t>(id);
    f.address = static_cast<uint16_t>(id);
    f.personality = Personality::Ch1;
    f.name = "Light " + std::to_string(id);
    f.bulb = "4e6c7b77a1a8";
    b.fixtures.push_back(f);
    bulbs++;
  }
  TEST_ASSERT_TRUE(bulbs > added);
  TEST_ASSERT_TRUE(configToJson(b, true).size() <= kSettingsMax);

  // groups too: a group of every light, refused once it doesn't fit
  NodeConfig g = c;
  g.fixtures.resize(40);
  size_t was = settingsBytes(g);
  int groups = 0;
  for (int id = 1; id <= static_cast<int>(kMaxGroups); id++) {
    GroupConfig gr;
    gr.id = static_cast<uint8_t>(id);
    gr.name = worstName();
    for (const FixtureConfig &f : g.fixtures) gr.lights.push_back(f.lightId);
    NodeConfig next = g;
    next.groups.push_back(gr);
    const size_t now = settingsBytes(next);
    if (!mayGrow("settings", was, now, kSettingsMax, Memory(), why)) break;
    g = next, was = now, groups++;
  }
  TEST_ASSERT_TRUE(groups > 0);
  TEST_ASSERT_TRUE(configToJson(g, true).size() <= kSettingsMax);
}

// Looks are recorded until the show is full: each holds every light (the most a look can), and
// the next is refused with the reason, and nothing changes
static void test_most_looks_fit() {
  FakeClock clock;
  FakeDriver drv;
  NodeCore node{drv, clock};
  Show show;
  Playback pb{clock, node.merger(), node.patch(), show};
  NodeConfig cfg;
  for (int id = 1; id <= 102; id++) addLight(cfg, static_cast<uint8_t>(id));  // a universe of 5-channel lights
  node.applyConfig(cfg);
  int looks = 0;
  for (int k = 0; k < 64; k++) {
    if (!pb.record(worstName(), 1000)) break;
    looks++;
  }
  TEST_ASSERT_TRUE(looks > 0 && looks < 64);
  TEST_ASSERT_TRUE_MESSAGE(pb.refusal().find("The show is full") == 0, pb.refusal().c_str());
  const size_t full = show.scenes.size();
  TEST_ASSERT_EQUAL(looks, full);
  const std::string j = showToJson(show);
  TEST_ASSERT_TRUE(j.size() <= kShowMax);
  char msg[80];
  snprintf(msg, sizeof(msg), "%d looks of 102 lights: %u bytes of show", looks, static_cast<unsigned>(j.size()));
  TEST_MESSAGE(msg);

  // recording over a look that's there is fine (the same size), a longer name isn't
  TEST_ASSERT_EQUAL(show.scenes[0].id, pb.record("", 1000, show.scenes[0].id));
  TEST_ASSERT_TRUE(pb.refusal().empty());
  TEST_ASSERT_TRUE(pb.setScene(show.scenes[1].id, "a", -1));  // smaller: taken
  TEST_ASSERT_TRUE(pb.refusal().empty());
  // a longer name is asked about like any growth (here the node's rule says no)
  pb.mayGrow = [](size_t, size_t, std::string &why) { return why = "no room", false; };
  TEST_ASSERT_FALSE(pb.setScene(show.scenes[1].id, worstName('\x01'), -1));
  TEST_ASSERT_EQUAL_STRING("no room", pb.refusal().c_str());
  TEST_ASSERT_EQUAL_STRING("a", show.scenes[1].name.c_str());
  TEST_ASSERT_TRUE(pb.setScene(show.scenes[1].id, "", 500));  // the fade alone doesn't grow it
  TEST_ASSERT_FALSE(pb.setScene(999, "x", -1));  // no such look: false, and no refusal
  TEST_ASSERT_TRUE(pb.refusal().empty());
  pb.mayGrow = nullptr;
  TEST_ASSERT_EQUAL(full, show.scenes.size());
}

// The settings and show at their limits make a cluster version every member takes
static void test_cluster_version_fits() {
  NodeConfig c = longestBase();
  std::string why;
  for (int id = 1; id <= 255 && roomForLight(c, Memory(), why); id++)
    c.fixtures.push_back(longestLight(static_cast<uint8_t>(id), static_cast<uint16_t>(id)));
  Show s;
  for (int k = 1; k <= 64; k++) {
    Scene sc;
    sc.id = static_cast<uint16_t>(k);
    sc.name = worstName();
    for (int id = 1; id <= 255; id++) {
      Show next = s;
      sc.lights.push_back(worstSceneLight(static_cast<uint8_t>(id)));
      next.scenes.push_back(sc);
      if (showBytes(next) > kShowMax) {
        sc.lights.pop_back();
        break;
      }
    }
    Show next = s;
    next.scenes.push_back(sc);
    if (showBytes(next) > kShowMax) break;
    s = next;
  }
  TEST_ASSERT_TRUE(showBytes(s) <= kShowMax);
  const std::string shared = sharedConfigJson(c), show = showToJson(s);
  const size_t blob = std::to_string(shared.size()).size() + 1 + shared.size() + show.size();  // (cluster_link's buildBlob)
  TEST_ASSERT_TRUE_MESSAGE(blob <= cluster::kMaxBlob, std::to_string(blob).c_str());
  // and the filesystem: both files and a save's temporary copy of the bigger one
  const std::string settings = configToJson(c, true);
  TEST_ASSERT_TRUE(settings.size() + show.size() + (settings.size() > show.size() ? settings.size() : show.size()) <= 96 * 1024);
}

// ---- refused before anything changes ------------------------------------------------------------

static void test_memory_rule() {
  std::string why;
  // 10 KB of show needs about 4 x 10 + 6 KB free, and a block for its text
  TEST_ASSERT_TRUE(mayGrow("show", 9000, 10000, kShowMax, Memory{60000, 30000}, why));
  TEST_ASSERT_FALSE(mayGrow("show", 9000, 10000, kShowMax, Memory{40000, 30000}, why));
  TEST_ASSERT_TRUE_MESSAGE(why.find("Not enough free memory") == 0, why.c_str());
  TEST_ASSERT_TRUE_MESSAGE(why.find("about 46 KB free, and 39 KB are") != std::string::npos, why.c_str());
  TEST_ASSERT_FALSE(mayGrow("show", 9000, 10000, kShowMax, Memory{60000, 9000}, why));  // no block for its text
  // smaller or the same is always taken, whatever memory there is
  TEST_ASSERT_TRUE(mayGrow("show", 10000, 10000, kShowMax, Memory{1000, 1000}, why));
  TEST_ASSERT_TRUE(mayGrow("show", 10000, 9000, kShowMax, Memory{1000, 1000}, why));
  // in a cluster, the settings count too (every member takes both in)
  TEST_ASSERT_FALSE(mayGrow("show", 9000, 10000, kShowMax, Memory{60000, 30000}, why, 5000));
  TEST_ASSERT_TRUE(why.find("the settings and show") != std::string::npos);
  // a new light needs its own room besides
  NodeConfig c;
  const size_t need = (settingsBytes(c) + kLightMax) * kMemoryFactor + kMemorySpare + kLightRam;
  TEST_ASSERT_TRUE(roomForLight(c, Memory{need, need}, why));
  TEST_ASSERT_FALSE(roomForLight(c, Memory{need - 1, need}, why));
}

// The page's whole show: one that's bigger and past the limit is refused and nothing is taken
static void test_show_edit_too_big() {
  Show big;
  for (int k = 1; k <= 64; k++) {
    Scene sc;
    sc.id = static_cast<uint16_t>(k);
    sc.name = worstName('a');
    for (int id = 1; id <= 40; id++) sc.lights.push_back(worstSceneLight(static_cast<uint8_t>(id)));
    big.scenes.push_back(sc);
  }
  TEST_ASSERT_TRUE(showBytes(big) > kShowMax);  // (made by older firmware, or a backup)
  const std::string bigJson = showToJson(big);

  Show show;
  uint32_t rev = 1;
  std::string err;
  TEST_ASSERT_TRUE(ShowEdit::TooBig == applyShowEdit(bigJson.data(), bigJson.size(), true, 1, rev, show, err));
  TEST_ASSERT_TRUE_MESSAGE(err.find("The show is full") == 0, err.c_str());
  TEST_ASSERT_EQUAL(0, show.scenes.size());
  TEST_ASSERT_EQUAL(1, rev);

  // a show over the limit already still loads, and runs, and can be made smaller
  Show loaded;
  TEST_ASSERT_TRUE_MESSAGE(showFromJson(bigJson, loaded, err), err.c_str());
  TEST_ASSERT_EQUAL(64, loaded.scenes.size());
  Show smaller = loaded;
  smaller.scenes.pop_back();
  const std::string sj = showToJson(smaller);
  TEST_ASSERT_TRUE(ShowEdit::Applied == applyShowEdit(sj.data(), sj.size(), true, 1, rev, loaded, err));
  TEST_ASSERT_EQUAL(63, loaded.scenes.size());
  // but not bigger
  TEST_ASSERT_TRUE(ShowEdit::TooBig == applyShowEdit(bigJson.data(), bigJson.size(), true, 2, rev, loaded, err));
  TEST_ASSERT_EQUAL(63, loaded.scenes.size());

  // the node's own rule (memory, the cluster) is asked when it's given
  Show none;
  const std::string one = "{\"scenes\":[{\"id\":1,\"name\":\"x\",\"lights\":[[1,255,0,0,0,0]]}]}";
  bool asked = false;
  auto refuse = [&](size_t, size_t, std::string &why) { return asked = true, why = "no", false; };
  TEST_ASSERT_TRUE(ShowEdit::TooBig == applyShowEdit(one.data(), one.size(), false, 0, rev, none, err, refuse));
  TEST_ASSERT_TRUE(asked);
  TEST_ASSERT_EQUAL_STRING("no", err.c_str());
}

// Adding lights to the look being edited is held to the limit as recording is
static void test_update_look_refused() {
  FakeClock clock;
  FakeDriver drv;
  NodeCore node{drv, clock};
  Show show;
  Playback pb{clock, node.merger(), node.patch(), show};
  NodeConfig cfg;
  for (int id = 1; id <= 4; id++) addLight(cfg, static_cast<uint8_t>(id));
  node.applyConfig(cfg);
  const uint16_t id = pb.record("Look", 0);
  TEST_ASSERT_TRUE(id > 0);
  show.scenes[0].lights.resize(1);  // it holds light 1 only
  pb.mayGrow = [](size_t, size_t, std::string &why) { return why = "full", false; };
  TEST_ASSERT_TRUE(pb.editScene(id));
  pb.setAll(FixtureValues{255, 255, 0, 0, 0, 0, 0, 0});
  TEST_ASSERT_FALSE(pb.updateScene());
  TEST_ASSERT_EQUAL_STRING("full", pb.refusal().c_str());
  TEST_ASSERT_EQUAL(1, show.scenes[0].lights.size());  // nothing taken
  pb.mayGrow = nullptr;
  TEST_ASSERT_TRUE(pb.updateScene());
  TEST_ASSERT_TRUE(pb.refusal().empty());
  TEST_ASSERT_EQUAL(4, show.scenes[0].lights.size());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_json_string);
  RUN_TEST(test_settings_bound_covers_the_text);
  RUN_TEST(test_show_bound_covers_the_text);
  RUN_TEST(test_most_lights_fit);
  RUN_TEST(test_most_looks_fit);
  RUN_TEST(test_cluster_version_fits);
  RUN_TEST(test_memory_rule);
  RUN_TEST(test_show_edit_too_big);
  RUN_TEST(test_update_look_refused);
  return UNITY_END();
}
