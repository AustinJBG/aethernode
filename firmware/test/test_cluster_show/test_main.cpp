// The cluster's show on each node (aether/cluster_show.h): carrying on as the next leader mid-fade
// with the last leader's submasters, effects and parks; console input passed on only when it
// changes; and which half of a received version changed.
#include <unity.h>

#include <cstring>
#include <string>
#include <vector>

#include "../fakes.h"
#include "aether/cluster_show.h"
#include "aether/config.h"
#include "aether/node_core.h"
#include "aether/playback.h"
#include "aether/restart_keep.h"

using namespace aether;
using namespace aether::cluster;

void setUp() {}
void tearDown() {}

struct NullDriver : OutputDriver {
  bool begin() override { return true; }
  void setFixture(uint16_t, const FixtureValues &) override {}
  void tick() override {}
  DriverStatus status() const override { return DriverStatus(); }
};

static FixtureValues fv(uint8_t dim, uint8_t r, uint8_t g, uint8_t b) {
  FixtureValues v;
  v.dim = dim, v.r = r, v.g = g, v.b = b;
  return v;
}

// One node's show: two lights in group 1, looks 1 (dark) and 2 (bright), and a cue list
// "1 at once, 2 over 10 s then follow after 0.5 s, 1 again"
struct Stage {
  NullDriver drv;
  NodeCore node;
  Show show;
  Playback pb;
  NodeConfig cfg;
  explicit Stage(FakeClock &clock) : node(drv, clock), pb(clock, node.merger(), node.patch(), show) {
    cfg.aputureSpeed = cfg.bulbSpeed = 0;
    addLight(cfg, 1);
    addLight(cfg, 2);
    GroupConfig g;
    g.id = 1, g.name = "All", g.lights = {1, 2};
    cfg.groups.push_back(g);
    node.applyConfig(cfg);
    node.merger().config().crossfadeMs = 0;
    Scene a, b;
    a.id = 1, a.name = "Dark", a.fadeMs = 0, a.lights = {{1, fv(0, 0, 0, 0)}, {2, fv(0, 0, 0, 0)}};
    b.id = 2, b.name = "Bright", b.fadeMs = 10000, b.lights = {{1, fv(200, 255, 100, 0)}, {2, fv(200, 0, 0, 255)}};
    show.scenes = {a, b};
    Cue c1, c2, c3;
    c1.sceneId = 1, c1.fadeMs = 0;
    c2.sceneId = 2, c2.follow = true, c2.followMs = 500;
    c3.sceneId = 1, c3.fadeMs = 0;
    show.lists[0].cues = {c1, c2, c3};
  }
  const FixtureValues &look(uint8_t id) const { return node.merger().merged(static_cast<size_t>(node.patch().indexOfLight(id))); }
};

static void run(FakeClock &clock, Stage &s, uint32_t ms) {
  for (uint32_t t = 0; t < ms; t += 10) {
    s.pb.tick();
    s.node.tick();
    clock.ms += 10;
  }
}

// A-61: the leader goes 4 s into a 10 s fade, with group 1 at 77, a chase and light 2 parked. The
// next leader carries on the fade from where it was (6 s left), follows on time and has the rest.
void test_take_over_mid_fade() {
  FakeClock clock;
  Stage lead(clock);
  TEST_ASSERT_TRUE(lead.pb.cueGo(1));
  run(clock, lead, 100);
  TEST_ASSERT_TRUE(lead.pb.cueGo(1));  // the 10 s fade
  run(clock, lead, 4000);
  const uint8_t mid = lead.look(1).dim;
  TEST_ASSERT_TRUE(mid > 60 && mid < 100);  // about 40%
  // What a member holds of it: the looks, the state and the timing, as the leader went quiet
  Carry c;
  for (uint8_t id = 1; id <= 2; id++) c.snap[id] = lead.look(id), c.hasSnap[id] = true;
  c.snapAt = clock.ms;
  c.timing = timingOf(lead.pb);
  c.timingAt = clock.ms - 400;  // its timing came a little before its last looks
  c.timing.lists[0].fadeLeftMs += 400, c.timing.lists[0].followLeftMs += 400;
  TEST_ASSERT_EQUAL(1, c.timing.lists.size());
  TEST_ASSERT_EQUAL(1, c.timing.lists[0].cue);
  TEST_ASSERT_TRUE(c.timing.lists[0].follow);
  c.state.cues[0] = 1;
  c.state.more = true;
  c.state.masters = {{1, 77}};
  ShowState::Fx fx;
  fx.id = 3, fx.type = static_cast<uint8_t>(EffectType::Chase), fx.periodMs = 2000, fx.size = 255, fx.spread = 255, fx.lights = {1, 2};
  c.state.effects = {fx};
  c.state.parked = {2};
  c.stateAt = clock.ms;
  // The member, 6 s later (the leader's timeout and the election), takes over
  FakeClock clockB;
  clockB.ms = clock.ms + 6000;
  Stage next(clockB);
  TEST_ASSERT_EQUAL(2, takeOver(c, clockB.ms, next.pb, next.node));
  TEST_ASSERT_EQUAL(77, next.node.groupMaster(1));
  TEST_ASSERT_EQUAL(1, next.node.effects().running().size());
  TEST_ASSERT_TRUE(next.node.effects().running()[0].spec.type == EffectType::Chase);
  TEST_ASSERT_EQUAL(2, next.node.effects().running()[0].spec.lights.size());
  TEST_ASSERT_TRUE(next.node.merger().parked(static_cast<size_t>(next.node.patch().indexOfLight(2))));
  TEST_ASSERT_EQUAL(1, next.pb.currentCue(1));
  run(clockB, next, 20);
  TEST_ASSERT_UINT8_WITHIN(4, mid, next.look(1).dim);  // carries on from the look it had
  run(clockB, next, 3000);
  TEST_ASSERT_TRUE(next.look(1).dim > mid + 20 && next.look(1).dim < 190);  // halfway through what was left
  run(clockB, next, 3100);
  TEST_ASSERT_EQUAL(200, next.look(1).dim);  // the fade's end, 6 s after the take-over
  TEST_ASSERT_EQUAL(1, next.pb.currentCue(1));
  run(clockB, next, 600);
  TEST_ASSERT_EQUAL(2, next.pb.currentCue(1));  // and the follow, on time
  TEST_ASSERT_EQUAL(0, next.look(1).dim);
  // Too old a copy: nothing is taken over
  Stage late(clockB);
  TEST_ASSERT_EQUAL(0, takeOver(c, clockB.ms + kSnapshotKeepMs, late.pb, late.node));
}

// A-77, A-71: a stand-alone node restarts 4 s into a 10 s fade, with group 1 at 77, the grand
// master at half, blackout on, light 2 parked and asleep. It comes back with all of it.
void test_restart_keeps_the_show() {
  FakeClock clock;
  Stage a(clock);
  TEST_ASSERT_TRUE(a.pb.cueGo(1));
  run(clock, a, 100);
  TEST_ASSERT_TRUE(a.pb.cueGo(1));  // the 10 s fade
  run(clock, a, 4000);
  a.node.setGroupMaster(1, 77);
  TEST_ASSERT_TRUE(a.node.park(2, fv(255, 9, 90, 9)));
  a.node.merger().setGrandMaster(128);
  a.pb.setLastScheduleKey(12345);
  run(clock, a, 20);
  a.node.sleep(2);
  run(clock, a, 20);
  a.node.merger().setBlackout(true);
  uint8_t buf[keep::kMaxBytes];
  const size_t n = keep::save(a.pb, a.node, a.cfg, 7, buf, sizeof(buf));
  TEST_ASSERT_TRUE(n > 0 && n < 200);
  TEST_ASSERT_EQUAL(0, keep::save(a.pb, a.node, a.cfg, 7, buf, 100));  // (too small: none)
  TEST_ASSERT_EQUAL(n, keep::save(a.pb, a.node, a.cfg, 7, buf, sizeof(buf)));
  keep::Snapshot s;
  TEST_ASSERT_FALSE(keep::decode(buf, sizeof(buf), 8, s));  // other firmware
  buf[n - 3] ^= 1;
  TEST_ASSERT_FALSE(keep::decode(buf, sizeof(buf), 7, s));  // damaged
  buf[n - 3] ^= 1;
  TEST_ASSERT_TRUE(keep::decode(buf, sizeof(buf), 7, s));
  TEST_ASSERT_TRUE(s.carry.state.blackout);
  TEST_ASSERT_EQUAL(128, s.carry.state.master);
  // The node after the restart: everything new, its clock from 0 again
  FakeClock clockB;
  clockB.ms = 2500;
  Stage b(clockB);
  TEST_ASSERT_EQUAL(2, keep::restore(s, clockB.ms, b.pb, b.node));
  b.node.merger().setGrandMaster(s.carry.state.master);  // (the caller's)
  b.node.merger().setBlackout(s.carry.state.blackout);
  TEST_ASSERT_TRUE(b.node.merger().blackout());
  TEST_ASSERT_EQUAL(128, b.node.merger().grandMaster());
  TEST_ASSERT_EQUAL(77, b.node.groupMaster(1));
  TEST_ASSERT_TRUE(b.node.merger().parked(1));
  TEST_ASSERT_EQUAL(1, b.pb.currentCue(1));
  TEST_ASSERT_EQUAL(12345, b.pb.lastScheduleKey());
  run(clockB, b, 20);
  run(clock, a, 20);
  TEST_ASSERT_TRUE(b.node.asleep(2));
  TEST_ASSERT_EQUAL(0, b.node.output(0).dim);  // blackout
  // Blackout off on both: the same output, light 2 still asleep
  a.node.merger().setBlackout(false);
  b.node.merger().setBlackout(false);
  run(clockB, b, 20);
  run(clock, a, 20);
  TEST_ASSERT_UINT8_WITHIN(3, a.node.output(0).dim, b.node.output(0).dim);
  TEST_ASSERT_UINT8_WITHIN(3, a.node.output(0).r, b.node.output(0).r);
  TEST_ASSERT_EQUAL(0, a.node.output(1).dim);
  TEST_ASSERT_EQUAL(0, b.node.output(1).dim);
  TEST_ASSERT_TRUE(b.look(2) == fv(255, 9, 90, 9));
  // and the fade goes on to its end, about 6 s on
  run(clockB, b, 6100);
  TEST_ASSERT_EQUAL(200, b.look(1).dim);
  TEST_ASSERT_EQUAL(1, b.pb.currentCue(1));
  // A power cut leaves noise; a factory reset forgets it
  keep::forget(buf, sizeof(buf));
  TEST_ASSERT_FALSE(keep::decode(buf, sizeof(buf), 7, s));
  uint8_t noise[keep::kMaxBytes];
  for (size_t i = 0; i < sizeof(noise); i++) noise[i] = static_cast<uint8_t>(i * 37 + 11);
  TEST_ASSERT_FALSE(keep::decode(noise, sizeof(noise), 7, s));
}

// A cue waiting for its delay, and a look recalled on its own, carry on too
void test_take_over_delay_and_look() {
  FakeClock clock;
  Stage lead(clock);
  lead.show.lists[0].cues[0].delayMs = 3000;
  TEST_ASSERT_TRUE(lead.pb.goScene(2, 8000));
  TEST_ASSERT_TRUE(lead.pb.cueGo(1));
  run(clock, lead, 1000);
  Carry c;
  for (uint8_t id = 1; id <= 2; id++) c.snap[id] = lead.look(id), c.hasSnap[id] = true;
  c.snapAt = c.timingAt = c.stateAt = clock.ms;
  c.timing = timingOf(lead.pb);
  TEST_ASSERT_EQUAL(2, c.timing.scene);
  TEST_ASSERT_UINT32_WITHIN(20, 7000, c.timing.sceneLeftMs);
  TEST_ASSERT_EQUAL(0, c.timing.lists[0].pending);
  TEST_ASSERT_UINT32_WITHIN(20, 2000, c.timing.lists[0].pendingLeftMs);
  c.state.cues[0] = 0;
  FakeClock clockB;
  clockB.ms = clock.ms + 5000;
  Stage next(clockB);
  TEST_ASSERT_EQUAL(2, takeOver(c, clockB.ms, next.pb, next.node));
  run(clockB, next, 1000);
  const uint8_t a = next.look(1).dim;
  TEST_ASSERT_TRUE(a > 0);  // the look's fade carries on
  run(clockB, next, 1100);
  TEST_ASSERT_EQUAL(0, next.look(1).dim);  // and the waiting cue (dark) came 2 s in
}

// O-05: the same packet again and again goes once (then once a second); a change goes within 30 ms
void test_forward_only_changes() {
  Forward f;
  uint8_t slots[16] = {0};
  uint32_t now = 1000;
  int frames = 0;
  for (int i = 0; i < 40; i++, now += 25) {
    f.take(1, 100, "Onyx", slots, sizeof(slots), now);
    if (f.due(now)) f.sent(now), frames++;
  }
  TEST_ASSERT_EQUAL(1, frames);
  slots[3] = 200;
  TEST_ASSERT_TRUE(f.take(1, 100, "Onyx", slots, sizeof(slots), now));
  TEST_ASSERT_FALSE(f.take(1, 100, "Onyx", slots, sizeof(slots), now));  // (the same again: nothing new)
  if (!f.due(now)) now += kForwardEveryMs;
  TEST_ASSERT_TRUE(f.due(now));
  f.sent(now);
  TEST_ASSERT_FALSE(f.due(now + kForwardKeepMs - 1));
  TEST_ASSERT_TRUE(f.due(now + kForwardKeepMs));  // the keep-alive
  TEST_ASSERT_TRUE(f.take(1, 120, "Onyx", slots, sizeof(slots), now));  // a priority change counts
  TEST_ASSERT_TRUE(f.take(1, 120, "Onyx 2", slots, sizeof(slots), now));  // and a name
}

// O-06: which half of a version differs from ours
void test_which_half_changed() {
  const std::string cfgText = "{\"universe\":1}", showText = "{\"scenes\":[]}";
  const std::string blob = std::to_string(cfgText.size()) + "\n" + cfgText + showText;
  Halves h = compareBlob(blob, hash(cfgText), hash(showText));
  TEST_ASSERT_TRUE(h.ok);
  TEST_ASSERT_FALSE(h.settings);
  TEST_ASSERT_FALSE(h.show);
  TEST_ASSERT_EQUAL_STRING(cfgText.c_str(), blob.substr(h.cfgAt, h.cfgLen).c_str());
  TEST_ASSERT_EQUAL_STRING(showText.c_str(), blob.substr(h.showAt, h.showLen).c_str());
  h = compareBlob(blob, hash(cfgText), hash(std::string("{}")));
  TEST_ASSERT_FALSE(h.settings);
  TEST_ASSERT_TRUE(h.show);
  h = compareBlob(blob, 1, hash(showText));
  TEST_ASSERT_TRUE(h.settings);
  TEST_ASSERT_FALSE(h.show);
  TEST_ASSERT_FALSE(compareBlob("99\n{}", 0, 0).ok);  // damaged
  TEST_ASSERT_FALSE(compareBlob("{}", 0, 0).ok);
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_take_over_mid_fade);
  RUN_TEST(test_take_over_delay_and_look);
  RUN_TEST(test_forward_only_changes);
  RUN_TEST(test_which_half_changed);
  RUN_TEST(test_restart_keeps_the_show);
  return UNITY_END();
}
