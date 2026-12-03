// Standalone playback: live values, scenes and fades, cue list, record, release, and how playback
// sits under the network in the merge.
#include <unity.h>

#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "../fakes.h"
#include "aether/config.h"
#include "aether/node_core.h"
#include "aether/json_alloc.h"
#include "aether/playback.h"

using namespace aether;

void setUp() {}
void tearDown() {}

struct FakeDriver : OutputDriver {  // (fire: the base's, unused here)
  std::vector<std::pair<uint16_t, FixtureValues>> sets;
  bool begin() override { return true; }
  void setFixture(uint16_t id, const FixtureValues &v) override { sets.push_back({id, v}); }
  void tick() override {}
  DriverStatus status() const override { return DriverStatus(); }
  const FixtureValues *last(uint16_t id) const {
    for (auto it = sets.rbegin(); it != sets.rend(); ++it)
      if (it->first == id) return &it->second;
    return nullptr;
  }
};

static std::vector<uint8_t> e131(uint16_t universe, uint8_t priority, uint8_t seq, const std::vector<uint8_t> &slots) {
  const size_t n = 126 + slots.size();
  std::vector<uint8_t> p(n, 0);
  auto put16 = [&](size_t at, uint16_t v) { p[at] = v >> 8, p[at + 1] = v & 0xff; };
  auto put32 = [&](size_t at, uint32_t v) { put16(at, v >> 16), put16(at + 2, v & 0xffff); };
  put16(0, 0x0010);
  const char id[12] = {'A', 'S', 'C', '-', 'E', '1', '.', '1', '7', 0, 0, 0};
  memcpy(&p[4], id, 12);
  put16(16, static_cast<uint16_t>(0x7000 | (n - 16)));
  put32(18, 4);
  for (int i = 0; i < 16; i++) p[22 + i] = static_cast<uint8_t>(0xA0 + i);
  put16(38, static_cast<uint16_t>(0x7000 | (n - 38)));
  put32(40, 2);
  strcpy(reinterpret_cast<char *>(&p[44]), "Onyx");
  p[108] = priority;
  p[111] = seq;
  put16(113, universe);
  put16(115, static_cast<uint16_t>(0x7000 | (n - 115)));
  p[117] = 0x02;
  p[118] = 0xa1;
  put16(121, 1);
  put16(123, static_cast<uint16_t>(slots.size() + 1));
  memcpy(&p[126], slots.data(), slots.size());
  return p;
}

static FixtureValues fv(uint8_t dim, uint8_t r, uint8_t g, uint8_t b, uint8_t w = 0) {
  FixtureValues v;
  v.dim = dim, v.r = r, v.g = g, v.b = b, v.w = w;
  return v;
}

struct Rig {
  FakeClock clock;
  FakeDriver drv;
  NodeCore node{drv, clock};
  Show show;
  Playback pb{clock, node.merger(), node.patch(), show};
  NodeConfig cfg;
  uint8_t ip[4] = {10, 0, 0, 5};
  uint8_t seq = 0;
  Rig() {
    cfg.aputureSpeed = cfg.bulbSpeed = 0;  // as set: the fades' own values
    addLight(cfg, 1);
    addLight(cfg, 2);
    node.applyConfig(cfg);
    node.merger().config().crossfadeMs = 0;
  }
  void run(uint32_t ms) {
    for (uint32_t i = 0; i < ms; i += 10) {
      pb.tick();
      node.tick();
      clock.ms += 10;
    }
  }
  void sacn(std::vector<uint8_t> slots) {
    auto p = e131(1, 100, ++seq, slots);
    node.onUdp(5568, p.data(), p.size(), ip, nullptr, 0);
  }
  Scene &scene(uint16_t id, uint32_t fadeMs, FixtureValues a, FixtureValues b, FadeCurve c = FadeCurve::Linear) {
    Scene s;
    s.id = id;
    s.name = "S" + std::to_string(id);
    s.fadeMs = fadeMs;
    s.curve = c;
    s.lights = {{1, a}, {2, b}};
    show.scenes.push_back(s);
    return show.scenes.back();
  }
};

// A-76: a minute the loop missed still runs, once; the autumn hour again runs nothing twice
void test_schedule_catches_up_a_missed_minute() {
  Rig r;
  r.scene(1, 0, fv(255, 255, 0, 0), fv(255, 255, 0, 0));
  ScheduleEvent ev;
  ev.minute = 18 * 60, ev.look = 1;
  r.show.schedule = {ev};
  TEST_ASSERT_EQUAL(0, r.pb.runSchedule(100, 3, 17 * 60 + 59));
  TEST_ASSERT_EQUAL(1, r.pb.runSchedule(100, 3, 18 * 60 + 2));  // 18:00 and 18:01 weren't called
  TEST_ASSERT_EQUAL(0, r.pb.runSchedule(100, 3, 18 * 60 + 3));
  // the autumn change: 18:59 back to 18:00, and the hour again
  TEST_ASSERT_EQUAL(0, r.pb.runSchedule(100, 3, 18 * 60 + 59));
  for (int m = 0; m < 60; m++) TEST_ASSERT_EQUAL(0, r.pb.runSchedule(100, 3, 18 * 60 + m));
  TEST_ASSERT_EQUAL(0, r.pb.runSchedule(100, 3, 19 * 60));
  // the spring change: 01:59 to 03:00 still runs a 02:30 event
  ScheduleEvent night;
  night.minute = 2 * 60 + 30, night.look = 1;
  r.show.schedule = {night};
  TEST_ASSERT_EQUAL(0, r.pb.runSchedule(101, 4, 1 * 60 + 59));
  TEST_ASSERT_EQUAL(1, r.pb.runSchedule(101, 4, 3 * 60));
  // over midnight, each minute on its own day: 23:58 Thursday to 00:01 Friday
  ScheduleEvent fri, thu;
  fri.minute = 0, fri.look = 1, fri.days = 1 << 5;
  thu = fri, thu.days = 1 << 4;
  r.show.schedule = {fri, thu};
  TEST_ASSERT_EQUAL(0, r.pb.runSchedule(101, 4, 23 * 60 + 58));
  TEST_ASSERT_EQUAL(1, r.pb.runSchedule(102, 5, 1));
  // a big jump (the clock set or put right) runs only the minute it lands on
  r.show.schedule = {ev};
  TEST_ASSERT_EQUAL(0, r.pb.runSchedule(110, 4, 12 * 60));
  TEST_ASSERT_EQUAL(0, r.pb.runSchedule(110, 4, 18 * 60 + 30));
  // the day number goes on by one over the new year (leap years too)
  TEST_ASSERT_EQUAL(scheduleDay(125, 364) + 1, scheduleDay(126, 0));  // 2025-12-31, 2026-01-01
  TEST_ASSERT_EQUAL(scheduleDay(124, 365) + 1, scheduleDay(125, 0));  // 2024 had 366 days
  TEST_ASSERT_EQUAL(scheduleDay(124, 59) + 1, scheduleDay(124, 60));
}

// A-126: a light put to sleep comes back when its look is recalled again (the same look)
void test_a_look_recalled_wakes_a_sleeping_light() {
  Rig r;
  r.pb.onWake = [&](uint8_t id) { r.node.wake(id); };
  r.scene(1, 0, fv(255, 255, 0, 0), fv(255, 0, 255, 0));
  TEST_ASSERT_TRUE(r.pb.goScene(1));
  r.run(50);
  TEST_ASSERT_EQUAL(255, r.node.output(0).dim);
  r.node.sleep(1);
  r.run(50);
  TEST_ASSERT_EQUAL(0, r.node.output(0).dim);
  TEST_ASSERT_TRUE(r.pb.goScene(1));
  r.run(50);
  TEST_ASSERT_EQUAL(255, r.node.output(0).dim);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->r);
  // a light set here wakes it too
  r.node.sleep(2);
  r.run(50);
  TEST_ASSERT_EQUAL(0, r.node.output(1).dim);
  TEST_ASSERT_TRUE(r.pb.setLight(2, fv(255, 0, 255, 0)));
  r.run(50);
  TEST_ASSERT_EQUAL(255, r.node.output(1).dim);
}

// A-142: a look deleted from under the cue list leaves it where it was
void test_deleting_a_look_keeps_the_cue_list_in_place() {
  Rig r;
  for (uint16_t id = 1; id <= 5; id++) {
    r.scene(id, 0, fv(255, static_cast<uint8_t>(id * 40), 0, 0), fv(255, 0, 0, 0));
    Cue c;
    c.sceneId = id;
    r.show.lists[0].cues.push_back(c);
  }
  TEST_ASSERT_TRUE(r.pb.cueGoTo(2));  // cue 3 (look 3)
  r.run(50);
  TEST_ASSERT_EQUAL(2, r.pb.currentCue());
  TEST_ASSERT_TRUE(r.pb.deleteScene(1));  // cue 1 goes: look 3 is now the second cue
  TEST_ASSERT_EQUAL(1, r.pb.currentCue());
  TEST_ASSERT_TRUE(r.pb.cueGo());  // GO runs look 4, as it would have
  r.run(50);
  TEST_ASSERT_EQUAL(160, r.drv.last(1)->r);
  // the current cue's own look goes: just before where it was, so GO runs the one after it
  TEST_ASSERT_TRUE(r.pb.deleteScene(4));
  TEST_ASSERT_EQUAL(1, r.pb.currentCue());
  TEST_ASSERT_TRUE(r.pb.cueGo());
  r.run(50);
  TEST_ASSERT_EQUAL(200, r.drv.last(1)->r);
  // the show changed some other way (a restore, the leader's): found again on the next tick
  std::swap(r.show.lists[0].cues[0], r.show.lists[0].cues[2]);  // [5, 3, 2]
  r.run(10);
  TEST_ASSERT_EQUAL(0, r.pb.currentCue());
  // a look being edited that's deleted ends the edit
  TEST_ASSERT_TRUE(r.pb.editScene(2));
  TEST_ASSERT_EQUAL(2, r.pb.editing());
  TEST_ASSERT_TRUE(r.pb.deleteScene(2));
  TEST_ASSERT_EQUAL(0, r.pb.editing());
}

// A-144: storing the programmer into a look that isn't on stage changes only the programmer's lights
void test_updating_a_look_off_stage_keeps_the_stage() {
  Rig r;
  r.scene(1, 0, fv(255, 10, 0, 0), fv(255, 20, 0, 0));
  r.scene(2, 0, fv(255, 0, 30, 0), fv(255, 0, 40, 0));
  TEST_ASSERT_TRUE(r.pb.goScene(2));
  r.run(50);
  TEST_ASSERT_TRUE(r.pb.setLight(1, fv(255, 99, 0, 0)));
  r.run(50);
  TEST_ASSERT_TRUE(r.pb.updateScene(1));
  r.run(50);
  TEST_ASSERT_EQUAL(99, r.drv.last(1)->r);  // as the programmer had it
  TEST_ASSERT_EQUAL(40, r.drv.last(2)->g);  // still look 2: look 1's light 2 didn't snap on
  TEST_ASSERT_EQUAL(0, r.drv.last(2)->r);
  TEST_ASSERT_EQUAL(99, findScene(r.show, 1)->lights[0].v.r);
  TEST_ASSERT_EQUAL(20, findScene(r.show, 1)->lights[1].v.r);
}

// A-143: the schedule's Clear all stops effects and parks, as Release does everywhere else
void test_schedule_clear_all_stops_effects_and_parks() {
  Rig r;
  r.pb.onReleaseAll = [&] {
    r.node.effects().stopAll();
    r.node.releaseParks();
  };
  EffectSpec sp;
  sp.lights = {1};
  sp.periodMs = 1000;
  sp.type = EffectType::Breathe;
  sp.size = 255;
  r.node.effects().start(sp, r.clock.millis());
  TEST_ASSERT_TRUE(r.node.park(2, fv(255, 0, 0, 77)));
  r.run(50);
  TEST_ASSERT_TRUE(r.node.effects().any());
  TEST_ASSERT_TRUE(r.node.merger().parked(1));
  ScheduleEvent off;
  off.minute = 23 * 60, off.act = ScheduleEvent::Do::Release;
  r.show.schedule = {off};
  TEST_ASSERT_EQUAL(1, r.pb.runSchedule(100, 3, 23 * 60));
  r.run(50);
  TEST_ASSERT_FALSE(r.node.effects().any());
  TEST_ASSERT_FALSE(r.node.merger().parked(1));
}

void test_show_json_round_trip_and_checks() {
  Show s;
  Scene a;
  a.id = 3, a.name = "Warm", a.fadeMs = 2500, a.lights = {{1, fv(255, 255, 120, 40)}};
  s.scenes.push_back(a);
  Cue c;
  c.sceneId = 3, c.name = "Walk-in", c.delayMs = 1000, c.follow = true, c.followMs = 500;
  s.lists[0].cues.push_back(c);
  CueList l2;
  l2.id = 4, l2.name = "Effects", l2.cues = {c};
  s.lists.push_back(l2);
  s.powerUpScene = 3;
  Show back;
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(showFromJson(showToJson(s), back, err), err.c_str());
  TEST_ASSERT_EQUAL(1, back.scenes.size());
  TEST_ASSERT_EQUAL(2500, back.scenes[0].fadeMs);
  TEST_ASSERT_EQUAL(120, back.scenes[0].lights[0].v.g);
  TEST_ASSERT_EQUAL(2, back.lists.size());
  TEST_ASSERT_EQUAL(-1, back.lists[0].cues[0].fadeMs);
  TEST_ASSERT_EQUAL(1000, back.lists[0].cues[0].delayMs);
  TEST_ASSERT_TRUE(back.lists[0].cues[0].follow);
  TEST_ASSERT_EQUAL(4, back.lists[1].id);
  TEST_ASSERT_EQUAL_STRING("Effects", back.lists[1].name.c_str());
  TEST_ASSERT_EQUAL(1, back.lists[1].cues.size());
  TEST_ASSERT_EQUAL(3, back.powerUpScene);
  TEST_ASSERT_EQUAL(2, cueCount(back));

  // Before 0.5.0 a show had one top-level cue list: it reads as list 1
  Show old;
  TEST_ASSERT_TRUE_MESSAGE(showFromJson(R"({"scenes":[{"id":1}],"cues":[{"scene":1},{"scene":1}]})", old, err), err.c_str());
  TEST_ASSERT_EQUAL(1, old.lists.size());
  TEST_ASSERT_EQUAL(1, old.lists[0].id);
  TEST_ASSERT_EQUAL_STRING("Main", old.lists[0].name.c_str());
  TEST_ASSERT_EQUAL(2, old.lists[0].cues.size());
  TEST_ASSERT_TRUE_MESSAGE(showFromJson("{}", old, err), err.c_str());  // an empty show still has list 1
  TEST_ASSERT_EQUAL(1, old.lists.size());
  TEST_ASSERT_FALSE(showFromJson(R"({"lists":[{"id":9}]})", old, err));                 // id 1-8
  TEST_ASSERT_FALSE(showFromJson(R"({"lists":[{"id":2},{"id":2}]})", old, err));        // twice
  TEST_ASSERT_FALSE(showFromJson(R"({"lists":[]})", old, err));                        // none
  TEST_ASSERT_FALSE(showFromJson(R"({"lists":[{"id":1,"cues":[{"scene":9}]}]})", old, err));

  TEST_ASSERT_FALSE(showFromJson(R"({"cues":[{"scene":9}]})", back, err));             // no such scene
  TEST_ASSERT_FALSE(showFromJson(R"({"powerUpScene":4})", back, err));                  // no such scene
  TEST_ASSERT_FALSE(showFromJson(R"({"scenes":[{"id":1},{"id":1}]})", back, err));      // twice
  TEST_ASSERT_FALSE(showFromJson(R"({"scenes":[{"id":1,"lights":[[1,300,0,0,0,0]]}]})", back, err));
  TEST_ASSERT_FALSE(showFromJson(R"({"scenes":[{"id":1,"fade":-2}]})", back, err));
  TEST_ASSERT_EQUAL(1, back.scenes.size());  // unchanged after errors
}

void test_live_value_drives_light() {
  Rig r;
  TEST_ASSERT_TRUE(r.pb.setLight(1, fv(255, 0, 255, 0)));
  r.run(20);
  TEST_ASSERT_NOT_NULL(r.drv.last(1));
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->g);
  TEST_ASSERT_NULL(r.drv.last(2));  // untouched light left alone
  TEST_ASSERT_FALSE(r.pb.setLight(9, fv(255, 0, 0, 0)));
}

void test_scene_fades() {
  Rig r;
  r.scene(1, 1000, fv(200, 255, 0, 0), fv(100, 0, 0, 255));
  TEST_ASSERT_TRUE(r.pb.goScene(1));
  r.run(500);
  const FixtureValues *a = r.drv.last(1);
  TEST_ASSERT_NOT_NULL(a);
  TEST_ASSERT_INT_WITHIN(15, 100, a->dim);  // about halfway from 0 to 200
  TEST_ASSERT_TRUE(r.pb.fading());
  r.run(600);
  TEST_ASSERT_EQUAL(200, r.drv.last(1)->dim);
  TEST_ASSERT_EQUAL(255, r.drv.last(2)->b);
  TEST_ASSERT_FALSE(r.pb.fading());
  // A-86: 49.7 days on, millis() has wrapped to 500 ms after the fade's start. The finished fade
  // must not replay from black.
  const uint32_t later = r.clock.ms;
  r.clock.ms = 1000 + 500;  // the fade started at 1000 (the fake clock's start)
  TEST_ASSERT_FALSE(r.pb.fading());
  r.run(20);
  TEST_ASSERT_EQUAL(200, r.drv.last(1)->dim);
  r.clock.ms = later;
  // fade override: 0 = snap
  r.scene(2, 5000, fv(10, 0, 0, 0), fv(10, 0, 0, 0));
  r.pb.goScene(2, 0);
  r.run(20);
  TEST_ASSERT_EQUAL(10, r.drv.last(1)->dim);
}

void test_network_takes_over_and_gives_back() {
  Rig r;
  r.pb.setLight(1, fv(255, 0, 0, 255));
  r.run(20);
  std::vector<uint8_t> s(512, 0);
  s[0] = 255, s[1] = 255;  // Onyx: light 1 red
  for (int i = 0; i < 5; i++) {
    r.sacn(s);
    r.run(100);
  }
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->r);
  TEST_ASSERT_EQUAL(0, r.drv.last(1)->b);
  r.run(3000);  // Onyx stops: playback (still running underneath) comes back
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->b);
  TEST_ASSERT_EQUAL(0, r.drv.last(1)->r);
}

void test_release_holds_look_and_hands_back() {
  Rig r;
  r.pb.setLight(1, fv(255, 0, 255, 0));
  r.run(20);
  const size_t n = r.drv.sets.size();
  r.pb.release();
  TEST_ASSERT_FALSE(r.pb.controls(1));
  r.run(1000);
  TEST_ASSERT_EQUAL(n, r.drv.sets.size());  // holds what it had
}

void test_cue_list_go_back_delay_follow() {
  Rig r;
  r.scene(1, 0, fv(255, 255, 0, 0), fv(255, 255, 0, 0));
  r.scene(2, 0, fv(255, 0, 255, 0), fv(255, 0, 255, 0));
  r.scene(3, 0, fv(255, 0, 0, 255), fv(255, 0, 0, 255));
  Cue c1, c2, c3;
  c1.sceneId = 1;
  c2.sceneId = 2, c2.delayMs = 500;
  c3.sceneId = 3;
  c2.follow = true, c2.followMs = 300;  // cue 2 runs cue 3 by itself
  r.show.lists[0].cues = {c1, c2, c3};

  TEST_ASSERT_TRUE(r.pb.cueGo());
  r.run(20);
  TEST_ASSERT_EQUAL(0, r.pb.currentCue());
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->r);

  r.pb.cueGo();  // cue 2 waits 500 ms
  r.run(300);
  TEST_ASSERT_TRUE(r.pb.cueWaiting());
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->r);
  r.run(300);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->g);
  r.run(400);  // follow: cue 3 after 300 ms
  TEST_ASSERT_EQUAL(2, r.pb.currentCue());
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->b);
  TEST_ASSERT_FALSE(r.pb.cueGo());  // end of the list

  TEST_ASSERT_TRUE(r.pb.cueBack());
  r.run(1000);  // going back doesn't follow forward again
  TEST_ASSERT_EQUAL(1, r.pb.currentCue());
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->g);
  TEST_ASSERT_TRUE(r.pb.cueGoTo(0));
  r.run(20);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->r);
  TEST_ASSERT_FALSE(r.pb.cueBack());
}

void test_cue_lists_run_independently() {
  Rig r;
  r.scene(1, 0, fv(255, 255, 0, 0), fv(0, 0, 0, 0));    // light 1 red
  r.scene(2, 0, fv(0, 0, 0, 0), fv(255, 0, 0, 255));    // light 2 blue
  r.scene(3, 0, fv(255, 0, 255, 0), fv(0, 0, 0, 0));    // light 1 green
  Cue a, b, c;
  a.sceneId = 1, b.sceneId = 2, c.sceneId = 3;
  a.follow = true, a.followMs = 200;  // list 1 runs cue 2 by itself
  r.show.lists[0].cues = {a, c};
  CueList l2;
  l2.id = 2, l2.name = "Side", l2.cues = {b};
  r.show.lists.push_back(l2);

  TEST_ASSERT_TRUE(r.pb.cueGo(1));
  TEST_ASSERT_TRUE(r.pb.cueGo(2));
  r.run(20);
  TEST_ASSERT_EQUAL(0, r.pb.currentCue(1));
  TEST_ASSERT_EQUAL(0, r.pb.currentCue(2));
  TEST_ASSERT_EQUAL(255, r.drv.last(2)->b);
  r.run(300);  // list 1 follows on, list 2 stays
  TEST_ASSERT_EQUAL(1, r.pb.currentCue(1));
  TEST_ASSERT_EQUAL(0, r.pb.currentCue(2));
  TEST_ASSERT_FALSE(r.pb.cueGo(2));  // end of list 2
  TEST_ASSERT_FALSE(r.pb.cueGo(3));  // no list 3
  TEST_ASSERT_FALSE(r.pb.cueGo(0));
  TEST_ASSERT_EQUAL(-1, r.pb.currentCue(3));
  r.pb.release();
  TEST_ASSERT_EQUAL(-1, r.pb.currentCue(1));
  TEST_ASSERT_EQUAL(-1, r.pb.currentCue(2));
}

void test_schedule() {
  Rig r;
  r.scene(1, 0, fv(255, 255, 0, 0), fv(255, 255, 0, 0));
  r.scene(2, 0, fv(255, 0, 0, 255), fv(255, 0, 0, 255));
  Cue c;
  c.sceneId = 2;
  r.show.lists[0].cues = {c};
  ScheduleEvent doors, list, off, weekend;
  doors.minute = 18 * 60 + 30, doors.look = 1;
  list.minute = 19 * 60, list.act = ScheduleEvent::Do::Go, list.list = 1;
  off.minute = 23 * 60, off.act = ScheduleEvent::Do::Release;
  weekend.minute = 18 * 60 + 30, weekend.look = 2, weekend.days = 0x41;  // Sunday and Saturday
  r.show.schedule = {doors, list, off, weekend};

  TEST_ASSERT_TRUE(scheduleDue(doors, 3, 18 * 60 + 30));
  TEST_ASSERT_FALSE(scheduleDue(doors, 3, 18 * 60 + 31));
  TEST_ASSERT_FALSE(scheduleDue(weekend, 3, 18 * 60 + 30));  // Wednesday
  TEST_ASSERT_TRUE(scheduleDue(weekend, 6, 18 * 60 + 30));   // Saturday
  ScheduleEvent offEv = doors;
  offEv.on = false;
  TEST_ASSERT_FALSE(scheduleDue(offEv, 3, 18 * 60 + 30));

  // Wednesday 18:30: doors only, once per minute however often it's called
  TEST_ASSERT_EQUAL(1, r.pb.runSchedule(100, 3, 18 * 60 + 30));
  TEST_ASSERT_EQUAL(0, r.pb.runSchedule(100, 3, 18 * 60 + 30));
  r.run(20);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->r);
  TEST_ASSERT_EQUAL(1, r.pb.runSchedule(100, 3, 19 * 60));  // GO cue list 1
  r.run(20);
  TEST_ASSERT_EQUAL(0, r.pb.currentCue(1));
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->b);
  TEST_ASSERT_EQUAL(1, r.pb.runSchedule(100, 3, 23 * 60));  // release
  TEST_ASSERT_FALSE(r.pb.controls(1));
  TEST_ASSERT_EQUAL(-1, r.pb.currentCue(1));
  // Same minute the next week runs again (a different day key)
  TEST_ASSERT_EQUAL(1, r.pb.runSchedule(107, 3, 18 * 60 + 30));
  // Saturday 18:30: both doors and weekend
  TEST_ASSERT_EQUAL(2, r.pb.runSchedule(110, 6, 18 * 60 + 30));

  // JSON round trip and checks
  Show back;
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(showFromJson(showToJson(r.show), back, err), err.c_str());
  TEST_ASSERT_EQUAL(4, back.schedule.size());
  TEST_ASSERT_EQUAL(18 * 60 + 30, back.schedule[0].minute);
  TEST_ASSERT_TRUE(back.schedule[1].act == ScheduleEvent::Do::Go);
  TEST_ASSERT_TRUE(back.schedule[2].act == ScheduleEvent::Do::Release);
  TEST_ASSERT_EQUAL(0x41, back.schedule[3].days);
  TEST_ASSERT_EQUAL(2, back.schedule[3].look);
  const char *bad[] = {
      R"({"scenes":[{"id":1}],"schedule":[{"time":"24:00","look":1}]})",
      R"({"scenes":[{"id":1}],"schedule":[{"time":"7","look":1}]})",
      R"({"scenes":[{"id":1}],"schedule":[{"time":"07:00","look":2}]})",     // no look 2
      R"({"scenes":[{"id":1}],"schedule":[{"time":"07:00","do":"go","list":3}]})",
      R"({"scenes":[{"id":1}],"schedule":[{"time":"07:00","do":"dance"}]})",
      R"({"scenes":[{"id":1}],"schedule":[{"time":"07:00","look":1,"days":200}]})",
  };
  for (const char *b : bad) TEST_ASSERT_FALSE_MESSAGE(showFromJson(b, back, err), b);
  TEST_ASSERT_TRUE_MESSAGE(showFromJson(R"({"scenes":[{"id":1}],"schedule":[{"time":"7:05","look":1}]})", back, err), err.c_str());
  TEST_ASSERT_EQUAL(7 * 60 + 5, back.schedule[0].minute);

  // Deleting a look drops its events
  TEST_ASSERT_TRUE(r.pb.deleteScene(1));
  TEST_ASSERT_EQUAL(3, r.show.schedule.size());
}

void test_record_captures_output() {
  Rig r;
  std::vector<uint8_t> s(512, 0);
  s[0] = 255, s[1] = 10, s[2] = 20, s[3] = 30;  // from Onyx
  s[5] = 128, s[9] = 200;
  r.sacn(s);
  r.run(20);
  const uint16_t id = r.pb.record("From Onyx", 1500);
  TEST_ASSERT_EQUAL(1, id);
  const Scene *sc = findScene(r.show, id);
  TEST_ASSERT_NOT_NULL(sc);
  TEST_ASSERT_EQUAL(2, sc->lights.size());
  TEST_ASSERT_EQUAL(20, sc->lights[0].v.g);
  TEST_ASSERT_EQUAL(200, sc->lights[1].v.w);
  TEST_ASSERT_EQUAL(1500, sc->fadeMs);
  TEST_ASSERT_EQUAL(id, r.pb.record("", 1000, id));  // record over it
  TEST_ASSERT_EQUAL_STRING("From Onyx", findScene(r.show, id)->name.c_str());
  TEST_ASSERT_EQUAL(1, r.show.scenes.size());
}

void test_delete_scene_removes_its_cues() {
  Rig r;
  r.scene(1, 0, fv(1, 0, 0, 0), fv(1, 0, 0, 0));
  r.scene(2, 0, fv(2, 0, 0, 0), fv(2, 0, 0, 0));
  Cue a, b;
  a.sceneId = 1, b.sceneId = 2;
  r.show.lists[0].cues = {a, b, a};
  CueList l2;
  l2.id = 2, l2.cues = {a};
  r.show.lists.push_back(l2);
  r.show.powerUpScene = 1;
  TEST_ASSERT_TRUE(r.pb.deleteScene(1));
  TEST_ASSERT_EQUAL(1, r.show.lists[0].cues.size());
  TEST_ASSERT_EQUAL(0, r.show.lists[1].cues.size());
  TEST_ASSERT_EQUAL(0, r.show.powerUpScene);
  TEST_ASSERT_FALSE(r.pb.deleteScene(1));
}

// A look's name and fade change on their own (A-89): the page used to save the whole show for
// them, and with it the cue and schedule edits it hadn't saved yet
void test_set_scene_changes_only_that_look() {
  Rig r;
  r.scene(1, 2000, fv(1, 0, 0, 0), fv(1, 0, 0, 0));
  r.scene(2, 3000, fv(2, 0, 0, 0), fv(2, 0, 0, 0));
  Cue a;
  a.sceneId = 2, a.name = "two";
  r.show.lists[0].cues = {a};
  ScheduleEvent e;
  e.act = ScheduleEvent::Do::Look, e.look = 1;
  r.show.schedule = {e};
  Show before = r.show;
  TEST_ASSERT_TRUE(r.pb.setScene(1, "", 5500));
  TEST_ASSERT_EQUAL(5500, r.show.scenes[0].fadeMs);
  TEST_ASSERT_EQUAL_STRING("S1", r.show.scenes[0].name.c_str());  // "" keeps the name
  TEST_ASSERT_TRUE(r.pb.setScene(1, "Wash", -1));
  TEST_ASSERT_EQUAL_STRING("Wash", r.show.scenes[0].name.c_str());
  TEST_ASSERT_EQUAL(5500, r.show.scenes[0].fadeMs);  // -1 keeps the fade
  TEST_ASSERT_EQUAL(3000, r.show.scenes[1].fadeMs);
  TEST_ASSERT_EQUAL_STRING("S2", r.show.scenes[1].name.c_str());
  TEST_ASSERT_TRUE(r.pb.setScene(1, std::string(40, 'x'), -1));
  TEST_ASSERT_EQUAL(32, r.show.scenes[0].name.size());
  TEST_ASSERT_FALSE(r.pb.setScene(9, "Nope", 1000));
  // everything but look 1 is as it was
  before.scenes[0] = r.show.scenes[0];
  TEST_ASSERT_EQUAL_STRING(showToJson(before).c_str(), showToJson(r.show).c_str());
}

void test_master_and_park() {
  Rig r;
  r.pb.setLight(1, fv(200, 255, 0, 0));
  r.run(20);
  r.node.merger().setGrandMaster(128);
  r.run(20);
  TEST_ASSERT_INT_WITHIN(2, 100, r.drv.last(1)->dim);
  r.node.merger().setGrandMaster(255);
  TEST_ASSERT_TRUE(r.node.park(1, fv(255, 0, 0, 0, 255)));
  r.run(20);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->w);
  r.pb.setLight(1, fv(255, 0, 255, 0));  // playback changes underneath a park: no effect
  r.run(20);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->w);
  TEST_ASSERT_TRUE(r.node.unpark(1));
  r.run(20);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->g);
}

void test_programmer_over_looks_clear_edit_update() {
  Rig r;
  r.scene(1, 0, fv(100, 255, 0, 0), fv(100, 0, 0, 255));
  r.pb.setLight(1, fv(255, 0, 255, 0));  // programmer: light 1 green
  r.pb.goScene(1, 0);                    // the look plays under it
  r.run(20);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->g);  // the programmer wins
  TEST_ASSERT_EQUAL(255, r.drv.last(2)->b);  // the look shows where the programmer isn't
  TEST_ASSERT_TRUE(r.pb.inProgrammer(1));
  TEST_ASSERT_EQUAL(1, r.pb.programmerCount());
  // clear over 1 s: back to the look
  r.pb.clearProgrammer(1000);
  TEST_ASSERT_FALSE(r.pb.inProgrammer(1));
  r.run(500);
  TEST_ASSERT_INT_WITHIN(20, 128, r.drv.last(1)->r);
  r.run(600);
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->r);
  TEST_ASSERT_EQUAL(100, r.drv.last(1)->dim);
  // a light with no look under it fades out when cleared, and nothing holds it after
  Rig q;
  q.pb.setLight(2, fv(200, 0, 0, 0, 255));
  q.run(20);
  q.pb.clearProgrammer(std::vector<uint8_t>{2}, 0);
  q.run(20);
  TEST_ASSERT_FALSE(q.pb.controls(2));
  // edit: the look goes into the programmer, live; change it and update
  TEST_ASSERT_TRUE(r.pb.editScene(1));
  TEST_ASSERT_EQUAL(1, r.pb.editing());
  TEST_ASSERT_EQUAL(2, r.pb.programmerCount());
  r.pb.setLight(2, fv(50, 0, 255, 0));
  r.run(20);
  TEST_ASSERT_EQUAL(255, r.drv.last(2)->g);
  TEST_ASSERT_TRUE(r.pb.updateScene());
  TEST_ASSERT_EQUAL(0, r.pb.editing());
  TEST_ASSERT_EQUAL(0, r.pb.programmerCount());
  r.run(20);
  TEST_ASSERT_EQUAL(255, r.drv.last(2)->g);  // nothing changed on stage
  TEST_ASSERT_EQUAL(50, r.drv.last(2)->dim);
  const Scene *sc = findScene(r.show, 1);
  TEST_ASSERT_EQUAL(50, sc->lights[1].v.dim);  // stored in the look
  TEST_ASSERT_EQUAL(255, sc->lights[0].v.r);   // untouched light kept
  // cancel drops the changes; update with nothing being edited fails
  r.pb.editScene(1);
  r.pb.setLight(1, fv(0, 0, 0, 0));
  r.pb.cancelEdit();
  TEST_ASSERT_EQUAL(0, r.pb.editing());
  TEST_ASSERT_EQUAL(255, findScene(r.show, 1)->lights[0].v.r);
  TEST_ASSERT_FALSE(r.pb.updateScene());
  TEST_ASSERT_FALSE(r.pb.editScene(99));
}

// A look's colour temperature and tint survive the show JSON; older 6-value lights still load
static void test_show_json_ct_gm() {
  Show s;
  Scene sc;
  sc.id = 1;
  sc.name = "warm";
  SceneLight a, b;
  a.lightId = 1, a.v.dim = 200, a.v.w = 255, a.v.ct = 40, a.v.gm = 100;
  b.lightId = 2, b.v.dim = 10, b.v.r = 255;
  sc.lights.push_back(a);
  sc.lights.push_back(b);
  s.scenes.push_back(sc);
  const std::string j = showToJson(s);
  TEST_ASSERT_TRUE(j.find("[1,200,0,0,0,255,40,100]") != std::string::npos);
  TEST_ASSERT_TRUE(j.find("[2,10,255,0,0,0]") != std::string::npos);
  Show back;
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(showFromJson(j, back, err), err.c_str());
  TEST_ASSERT_TRUE(back.scenes[0].lights[0].v == a.v);
  TEST_ASSERT_TRUE(back.scenes[0].lights[1].v == b.v);
  TEST_ASSERT_FALSE(showFromJson("{\"scenes\":[{\"id\":1,\"lights\":[[1,2,3,4,5,6,7]]}]}", back, err));
}

// A look's Go and a cue's Go fire the lights whose look has a one-shot effect (Explosion), every
// time; a look without one fires nothing
static void test_go_fires_one_shot_effects() {
  Rig r;
  std::vector<uint8_t> fired;
  r.pb.onFire = [&](uint8_t id) { fired.push_back(id); };
  Scene a;
  a.id = 1, a.name = "Boom";
  SceneLight l1{1, fv(255, 255, 255, 255)};
  l1.v.setFx(8, 0);
  SceneLight l2{2, fv(255, 0, 0, 255)};
  a.lights = {l1, l2};
  Scene b;
  b.id = 2, b.name = "Candle";
  SceneLight c1{1, fv(255, 0, 0, 0, 255)};
  c1.v.setFx(5, 0);
  b.lights = {c1};
  r.show.scenes = {a, b};
  TEST_ASSERT_TRUE(r.pb.goScene(1));
  TEST_ASSERT_EQUAL(1, fired.size());
  TEST_ASSERT_EQUAL(1, fired[0]);
  TEST_ASSERT_TRUE(r.pb.goScene(1));  // the same look again fires again
  TEST_ASSERT_EQUAL(2, fired.size());
  TEST_ASSERT_TRUE(r.pb.goScene(2));
  TEST_ASSERT_EQUAL(2, fired.size());
  Cue q;
  q.sceneId = 1;
  r.show.lists[0].cues = {q};
  TEST_ASSERT_TRUE(r.pb.cueGo());
  TEST_ASSERT_EQUAL(3, fired.size());
}

// ---- what used to lose a saved show (0.19.13) -----------------------------------------------------

static void test_clip_utf8() {
  std::string a = "short";
  clipUtf8(a);
  TEST_ASSERT_EQUAL_STRING("short", a.c_str());
  std::string b(40, 'x');
  clipUtf8(b);
  TEST_ASSERT_EQUAL(32, static_cast<int>(b.size()));
  // 31 letters and a curly apostrophe (3 bytes): cut before the apostrophe, not through it
  std::string c = std::string(31, 'a') + "\xE2\x80\x99" + "s";
  clipUtf8(c);
  TEST_ASSERT_EQUAL(31, static_cast<int>(c.size()));
  // a two-byte character that ends exactly at the limit stays whole
  std::string d = std::string(30, 'a') + "\xC3\xA9" + "zz";
  clipUtf8(d);
  TEST_ASSERT_EQUAL(32, static_cast<int>(d.size()));
  TEST_ASSERT_EQUAL_HEX8(0xA9, static_cast<uint8_t>(d[31]));
}

// A look name of 32 characters with one curly apostrophe is 34 bytes. It was recorded as it came,
// saved, and then the whole show was refused at the next restart.
static void test_recorded_long_name_still_loads() {
  Rig r;
  const std::string longName = std::string(31, 'n') + "\xE2\x80\x99";
  const uint16_t id = r.pb.record(longName, 1000);
  TEST_ASSERT_TRUE(id != 0);
  TEST_ASSERT_TRUE(findScene(r.show, id)->name.size() <= 32);
  TEST_ASSERT_EQUAL(0, r.pb.record("x", 1000, 1000));  // ids stop at 999
  Show back;
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(showFromJson(showToJson(r.show), back, err), err.c_str());
  TEST_ASSERT_EQUAL(static_cast<int>(r.show.scenes.size()), static_cast<int>(back.scenes.size()));
}

// A file saved before this fix can hold names over 32 bytes: they're shortened, not a reason to
// refuse the show
static void test_show_with_long_names_loads_shortened() {
  const std::string json = "{\"scenes\":[{\"id\":1,\"name\":\"" + std::string(40, 'x') +
                           "\",\"lights\":[]}],\"lists\":[{\"id\":1,\"name\":\"" + std::string(50, 'y') +
                           "\",\"cues\":[{\"scene\":1,\"name\":\"" + std::string(33, 'z') + "\"}]}]," +
                           "\"schedule\":[{\"name\":\"" + std::string(60, 'w') + "\",\"time\":\"18:30\",\"do\":\"release\"}]}";
  Show s;
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(showFromJson(json, s, err), err.c_str());
  TEST_ASSERT_EQUAL(32, static_cast<int>(s.scenes[0].name.size()));
  TEST_ASSERT_EQUAL(32, static_cast<int>(s.lists[0].name.size()));
  TEST_ASSERT_EQUAL(32, static_cast<int>(s.lists[0].cues[0].name.size()));
  TEST_ASSERT_EQUAL(32, static_cast<int>(s.schedule[0].name.size()));
}

// A heap with `left` bytes in it. As on a real one, freeing gives memory back and making a block
// smaller never fails (ArduinoJson relies on that when it trims a document).
struct CappedAllocator : ArduinoJson::Allocator {
  size_t left;
  std::map<void *, size_t> sizes;
  explicit CappedAllocator(size_t n) : left(n) {}
  void *allocate(size_t n) override {
    if (n > left) return nullptr;
    void *p = malloc(n);
    if (p) left -= n, sizes[p] = n;
    return p;
  }
  void deallocate(void *p) override {
    if (!p) return;
    left += sizes[p];
    sizes.erase(p);
    free(p);
  }
  void *reallocate(void *p, size_t n) override {
    const size_t old = p ? sizes[p] : 0;
    if (n > old && n - old > left) return nullptr;
    void *q = realloc(p, n ? n : 1);  // (realloc to 0 would free it)
    if (!q) return nullptr;
    left = left + old - n;
    if (p) sizes.erase(p);
    sizes[q] = n;
    return q;
  }
};

// With no memory ArduinoJson leaves out what doesn't fit, and what comes out is valid JSON with
// looks or lights missing. That was saved over the show and sent to the cluster. Now the answer is
// the whole text or "", never part of it.
static void test_no_memory_never_gives_part_of_a_show_or_settings() {
  Show s;
  for (int i = 1; i <= 60; i++) {
    Scene sc;
    sc.id = static_cast<uint16_t>(i);
    sc.name = "Look " + std::to_string(i);
    SceneLight a, b;
    a.lightId = 1, a.v.dim = 200, b.lightId = 2, b.v.dim = 100;
    sc.lights = {a, b};
    s.scenes.push_back(sc);
  }
  NodeConfig cfg;
  for (uint8_t id = 1; id <= 20; id++) addLight(cfg, id);
  const std::string fullShow = showToJson(s), fullCfg = configToJson(cfg, true), fullShared = sharedConfigJson(cfg);
  TEST_ASSERT_TRUE(fullShow.size() > 2000);
  TEST_ASSERT_TRUE(fullCfg.size() > 800);
  TEST_ASSERT_FALSE(fullShared.empty());
  bool sawFailure = false;
  for (size_t cap : {size_t(64), size_t(300), size_t(1000), size_t(2500), size_t(6000), size_t(15000)}) {
    CappedAllocator a1(cap), a2(cap), a3(cap);
    setJsonAllocator(&a1);
    const std::string gotShow = showToJson(s);
    setJsonAllocator(&a2);
    const std::string gotCfg = configToJson(cfg, true);
    setJsonAllocator(&a3);
    const std::string gotShared = sharedConfigJson(cfg);
    setJsonAllocator(nullptr);
    TEST_ASSERT_TRUE(gotShow.empty() || gotShow == fullShow);
    TEST_ASSERT_TRUE(gotCfg.empty() || gotCfg == fullCfg);
    TEST_ASSERT_TRUE(gotShared.empty() || gotShared == fullShared);
    sawFailure = sawFailure || gotShow.empty() || gotCfg.empty();
  }
  TEST_ASSERT_TRUE(sawFailure);
  // Reading says so too, and leaves the show it was given alone
  CappedAllocator tiny(64);
  setJsonAllocator(&tiny);
  Show keep = s;
  std::string err;
  const bool ok = showFromJson(fullShow, keep, err);
  setJsonAllocator(nullptr);
  TEST_ASSERT_FALSE(ok);
  TEST_ASSERT_EQUAL(60, static_cast<int>(keep.scenes.size()));
}

// A full universe with these slots first (the sender's whole frame, as a console sends it)
static std::vector<uint8_t> dmx(std::initializer_list<uint8_t> first) {
  std::vector<uint8_t> s(512, 0);
  size_t i = 0;
  for (uint8_t v : first) s[i++] = v;
  return s;
}

// A page on a member picked "the next free id" from its copy of the show, which another page had
// since used: Record replaced that look and said "Recorded". A new look now never replaces one.
void test_record_as_new_never_replaces_a_look() {
  Rig r;
  r.sacn(dmx({200, 255, 0, 0, 0, 100, 0, 255, 0, 0}));
  r.run(50);
  const uint16_t id = r.pb.record("The designer's", 1500);
  TEST_ASSERT_TRUE(id > 0);
  const Scene before = *findScene(r.show, id);
  r.sacn(dmx({10, 0, 0, 255, 0, 10, 0, 0, 255, 0}));
  r.run(50);
  TEST_ASSERT_EQUAL(0, r.pb.record("Tablet", 500, id, true));  // taken: nothing is recorded
  const Scene *after = findScene(r.show, id);
  TEST_ASSERT_NOT_NULL(after);
  TEST_ASSERT_EQUAL_STRING("The designer's", after->name.c_str());
  TEST_ASSERT_EQUAL(1500, after->fadeMs);
  TEST_ASSERT_TRUE(after->lights[0].v == before.lights[0].v);
  TEST_ASSERT_EQUAL(1, static_cast<int>(r.show.scenes.size()));
  // a free id is recorded as asked, and Re-record (not new) still replaces
  TEST_ASSERT_EQUAL(id + 1, r.pb.record("Tablet", 500, id + 1, true));
  TEST_ASSERT_EQUAL(id, r.pb.record("", 700, id));
  TEST_ASSERT_EQUAL(700, findScene(r.show, id)->fadeMs);
  TEST_ASSERT_FALSE(findScene(r.show, id)->lights[0].v == before.lights[0].v);
}

// A page that has been open since morning saved one fade, and with it its whole old copy of the
// show: every look and cue changed from other pages since was undone. A show is now only taken
// from a page that loaded the revision the node holds.
void test_stale_show_is_not_taken() {
  Rig r;
  r.scene(1, 1000, fv(255, 255, 0, 0), fv(0, 0, 0, 0));
  uint32_t rev = 41;
  const std::string morning = showToJson(r.show);  // the page's copy
  // another page records a look: the show moves on
  r.sacn(dmx({200, 255, 0, 0, 0, 100, 0, 255, 0, 0}));
  r.run(50);
  TEST_ASSERT_TRUE(r.pb.record("Evening", 1000) > 0);
  rev++;
  const std::string now = showToJson(r.show);
  std::string err;
  TEST_ASSERT_TRUE(ShowEdit::Stale == applyShowEdit(morning.data(), morning.size(), true, 41, rev, r.show, err));
  TEST_ASSERT_EQUAL(42, rev);
  TEST_ASSERT_EQUAL_STRING(now.c_str(), showToJson(r.show).c_str());  // nothing undone
  TEST_ASSERT_FALSE(err.empty());
  // the page loads the show again and makes its change on top of it
  Show mine;
  TEST_ASSERT_TRUE(showFromJson(now, mine, err));
  mine.scenes[0].fadeMs = 2500;
  const std::string edit = showToJson(mine);
  TEST_ASSERT_TRUE(ShowEdit::Applied == applyShowEdit(edit.data(), edit.size(), true, 42, rev, r.show, err));
  TEST_ASSERT_EQUAL(43, rev);
  TEST_ASSERT_EQUAL(2500, r.show.scenes[0].fadeMs);
  TEST_ASSERT_EQUAL(2, static_cast<int>(r.show.scenes.size()));
  // a show that can't be read changes nothing, and a sender that names no revision (Companion,
  // a script, a page from before) is taken as before
  const char *bad = "{\"scenes\":[{\"id\":1},{\"id\":1}]}";
  TEST_ASSERT_TRUE(ShowEdit::Bad == applyShowEdit(bad, strlen(bad), true, 43, rev, r.show, err));
  TEST_ASSERT_EQUAL(43, rev);
  TEST_ASSERT_EQUAL(2, static_cast<int>(r.show.scenes.size()));
  TEST_ASSERT_TRUE(ShowEdit::Applied == applyShowEdit(morning.data(), morning.size(), false, 0, rev, r.show, err));
  TEST_ASSERT_EQUAL(44, rev);
  TEST_ASSERT_EQUAL(1, static_cast<int>(r.show.scenes.size()));
  rev = 0xFFFFFFFFu;  // the revision is never 0
  TEST_ASSERT_TRUE(ShowEdit::Applied == applyShowEdit(morning.data(), morning.size(), true, 0xFFFFFFFFu, rev, r.show, err));
  TEST_ASSERT_EQUAL(1, rev);
}

// Clear (and editing, updating or cancelling a look) asks every light ID to let go. That used to
// make a state for each of the 255, about 10 KB in the middle of a show, on a rig with two lights.
static void test_clear_makes_no_light_states() {
  Rig r;
  TEST_ASSERT_EQUAL(0, static_cast<int>(r.pb.lightStates()));
  r.pb.clearProgrammer(1000);
  r.pb.clearProgrammer(0);
  r.pb.clearProgrammer(std::vector<uint8_t>{1, 2, 200}, 0);
  TEST_ASSERT_EQUAL(0, static_cast<int>(r.pb.lightStates()));
  TEST_ASSERT_EQUAL(0, static_cast<int>(r.pb.programmerCount()));
  // and with something recorded and recalled, only the lights in use have one
  r.sacn(dmx({200, 255, 0, 0, 0, 100, 0, 255, 0, 0}));
  r.run(50);
  const uint16_t id = r.pb.record("Look", 0);
  TEST_ASSERT_TRUE(r.pb.goScene(id));
  r.run(50);
  r.pb.clearProgrammer(0);
  TEST_ASSERT_TRUE(r.pb.lightStates() <= 4);  // two lights, a look state and at most a programmer state each
}

// A member names the leader's effects from a number in the leader's frame. One from a later
// firmware with more effects must not read past the table of names.
static void test_effect_name_of_an_unknown_effect() {
  TEST_ASSERT_EQUAL_STRING("chase", effectName(EffectType::Chase));
  TEST_ASSERT_EQUAL_STRING("strobe", effectName(EffectType::Strobe));
  TEST_ASSERT_EQUAL_STRING("effect", effectName(static_cast<EffectType>(5)));
  TEST_ASSERT_EQUAL_STRING("effect", effectName(static_cast<EffectType>(255)));
}

// The text of a document is asked for in one piece, where the answer can be "no". Written into a
// string that grows by doubling, a failed growth stopped the node.
static void test_json_text_needs_one_block_or_gives_nothing() {
  JsonDocument d;
  d["name"] = std::string(5000, 'x');
  const std::string full = jsonText(d);
  TEST_ASSERT_EQUAL(measureJson(d), full.size());
  CappedAllocator small(1000);  // room for nothing that size
  setJsonAllocator(&small);
  const std::string none = jsonText(d);
  std::string part = "left over";
  const bool ok = jsonTextOf(d["name"], part);
  setJsonAllocator(nullptr);
  TEST_ASSERT_TRUE(none.empty());
  TEST_ASSERT_FALSE(ok);
  TEST_ASSERT_TRUE(part.empty());
  CappedAllocator enough(20000);
  setJsonAllocator(&enough);
  const std::string again = jsonText(d);
  setJsonAllocator(nullptr);
  TEST_ASSERT_TRUE(again == full);
}

// One allocation fails (the at-th), wherever it falls; the rest work. Shrinking never fails.
struct FailOnceAllocator : ArduinoJson::Allocator {
  size_t count = 0, at;
  bool failed = false;
  std::map<void *, size_t> sizes;
  explicit FailOnceAllocator(size_t n) : at(n) {}
  bool fail() {
    if (count++ != at) return false;
    failed = true;
    return true;
  }
  void *allocate(size_t n) override {
    if (fail()) return nullptr;
    void *p = malloc(n ? n : 1);
    if (p) sizes[p] = n;
    return p;
  }
  void deallocate(void *p) override {
    if (!p) return;
    sizes.erase(p);
    free(p);
  }
  void *reallocate(void *p, size_t n) override {
    const size_t old = p ? sizes[p] : 0;
    if (n > old && fail()) return nullptr;
    void *q = realloc(p, n ? n : 1);
    if (!q) return nullptr;
    if (p) sizes.erase(p);
    sizes[q] = n;
    return q;
  }
};

// T-03: the capped heap above runs out at a few sizes; here each allocation in turn fails, so every
// place one can fail is tried. Reading a show always says so and leaves the show it was given
// alone; writing a show or the settings gives the whole text or none.
static void test_a_failure_at_any_allocation_is_caught() {
  Show s;
  for (int i = 1; i <= 12; i++) {
    Scene sc;
    sc.id = static_cast<uint16_t>(i);
    sc.name = "Look " + std::to_string(i);
    SceneLight a, b;
    a.lightId = 1, a.v.dim = 200, b.lightId = 2, b.v.dim = 100;
    sc.lights = {a, b};
    s.scenes.push_back(sc);
  }
  NodeConfig cfg;
  for (uint8_t id = 1; id <= 8; id++) addLight(cfg, id);
  const std::string fullShow = showToJson(s), fullCfg = configToJson(cfg, true);
  TEST_ASSERT_FALSE(fullShow.empty());
  TEST_ASSERT_FALSE(fullCfg.empty());
  int failures = 0;
  for (size_t at = 0; at < 5000; at++) {
    FailOnceAllocator r(at);
    setJsonAllocator(&r);
    Show other;
    other.scenes.push_back(s.scenes[0]);
    std::string err;
    const bool ok = showFromJson(fullShow, other, err);
    setJsonAllocator(nullptr);
    if (!r.failed) {  // past the last allocation: it worked
      TEST_ASSERT_TRUE(ok);
      TEST_ASSERT_EQUAL(12, static_cast<int>(other.scenes.size()));
      break;
    }
    failures++;
    TEST_ASSERT_FALSE(ok);
    TEST_ASSERT_EQUAL(1, static_cast<int>(other.scenes.size()));
    TEST_ASSERT_FALSE(err.empty());
  }
  TEST_ASSERT_TRUE(failures > 0);
  for (size_t at = 0; at < 5000; at++) {
    FailOnceAllocator w1(at), w2(at);
    setJsonAllocator(&w1);
    const std::string gotShow = showToJson(s);
    setJsonAllocator(&w2);
    const std::string gotCfg = configToJson(cfg, true);
    setJsonAllocator(nullptr);
    TEST_ASSERT_TRUE(gotShow.empty() || gotShow == fullShow);
    TEST_ASSERT_TRUE(gotCfg.empty() || gotCfg == fullCfg);
    if (!w1.failed && !w2.failed) break;
  }
}

// T-10: the old leader ran 18:30's Go and went; the member that takes over in that minute doesn't run
// it again (the list advanced twice), and runs the next minute's as usual
void test_schedule_not_run_twice_over_a_leader_change() {
  Rig r;
  r.scene(1, 0, fv(255, 255, 0, 0), fv(255, 255, 0, 0));
  ScheduleEvent a, b;
  a.minute = 18 * 60 + 30, a.look = 1;
  b.minute = 18 * 60 + 31, b.look = 1;
  r.show.schedule = {a, b};
  r.pb.scheduleSeen(100, 18 * 60 + 29);  // a member, each second
  r.pb.scheduleSeen(100, 18 * 60 + 30);
  TEST_ASSERT_EQUAL(0, r.pb.runSchedule(100, 3, 18 * 60 + 30));  // the lead, in the same minute
  TEST_ASSERT_EQUAL(1, r.pb.runSchedule(100, 3, 18 * 60 + 31));
  // a member that took the lead after a quiet spell still catches up the minutes it hadn't seen
  Rig m;
  m.scene(1, 0, fv(255, 255, 0, 0), fv(255, 255, 0, 0));
  m.show.schedule = {a};
  m.pb.scheduleSeen(100, 18 * 60 + 28);
  TEST_ASSERT_EQUAL(1, m.pb.runSchedule(100, 3, 18 * 60 + 32));
}

// 0.30.0: Release on one scene. Scene 1 holds lights 1 and 2, then scene 2 takes light 2. Releasing
// scene 1 fades light 1 out over scene 1's fade and lets it go; light 2 stays on scene 2.
void test_release_a_scene() {
  Rig r;
  r.scene(1, 1000, fv(200, 255, 0, 0), fv(200, 0, 255, 0));
  Scene &two = r.scene(2, 0, fv(0, 0, 0, 0), fv(150, 0, 0, 255));
  two.lights = {{2, fv(150, 0, 0, 255)}};
  TEST_ASSERT_TRUE(r.pb.goScene(1, 0));
  TEST_ASSERT_TRUE(r.pb.goScene(2));
  r.run(50);
  TEST_ASSERT_EQUAL(1, r.pb.owner(1));
  TEST_ASSERT_EQUAL(2, r.pb.owner(2));
  TEST_ASSERT_TRUE(r.pb.releaseScene(1));
  r.run(500);
  const uint8_t half = r.drv.last(1)->dim;
  TEST_ASSERT_TRUE_MESSAGE(half > 60 && half < 140, std::to_string(half).c_str());  // halfway out
  TEST_ASSERT_EQUAL(255, r.drv.last(1)->r);  // its colour stays as it fades
  r.run(600);
  TEST_ASSERT_FALSE(r.pb.controls(1));  // let go
  TEST_ASSERT_EQUAL(0, r.drv.last(1)->dim);
  TEST_ASSERT_TRUE(r.pb.controls(2));
  TEST_ASSERT_EQUAL(150, r.drv.last(2)->dim);
  TEST_ASSERT_EQUAL(255, r.drv.last(2)->b);
  // releasing it again, or a scene that isn't there, changes nothing
  TEST_ASSERT_TRUE(r.pb.releaseScene(1));
  TEST_ASSERT_FALSE(r.pb.releaseScene(7));
  r.run(50);
  TEST_ASSERT_EQUAL(150, r.drv.last(2)->dim);
  // a given fade: 0 lets go at once
  TEST_ASSERT_TRUE(r.pb.releaseScene(2, 0));
  r.run(20);
  TEST_ASSERT_FALSE(r.pb.controls(2));
}

// Go on a scene while it is releasing takes it back up; the programmer over a released light keeps it
void test_release_then_go_again_and_the_programmer() {
  Rig r;
  r.scene(1, 1000, fv(200, 255, 0, 0), fv(200, 0, 255, 0));
  r.pb.goScene(1, 0);
  r.run(50);
  r.pb.releaseScene(1);
  r.run(300);
  r.pb.goScene(1, 0);
  r.run(1500);
  TEST_ASSERT_TRUE(r.pb.controls(1));
  TEST_ASSERT_EQUAL(200, r.drv.last(1)->dim);
  TEST_ASSERT_EQUAL(1, r.pb.owner(1));
  // light 2 in the programmer: releasing the scene lets light 1 go, light 2 stays as programmed
  TEST_ASSERT_TRUE(r.pb.setLight(2, fv(90, 1, 2, 3)));
  r.pb.releaseScene(1, 0);
  r.run(50);
  TEST_ASSERT_FALSE(r.pb.controls(1));
  TEST_ASSERT_TRUE(r.pb.controls(2));
  TEST_ASSERT_EQUAL(90, r.drv.last(2)->dim);
  // and clearing the programmer then: nothing under it, so the light goes out
  r.pb.clearProgrammer(0);
  r.run(50);
  TEST_ASSERT_FALSE(r.pb.controls(2));
  // over a fade too, and dark is the last value it gets (it used to stop a step short of dark)
  TEST_ASSERT_TRUE(r.pb.setLight(2, fv(200, 1, 2, 3)));
  r.run(20);
  r.pb.clearProgrammer(300);
  r.run(400);
  TEST_ASSERT_FALSE(r.pb.controls(2));
  TEST_ASSERT_EQUAL(0, r.drv.last(2)->dim);
}

// Release on a cuelist: the lights its cues hold fade out over the current cue's fade, the list
// goes back to before cue 1 (GO runs cue 1), and a scene recalled on its own is left alone
void test_release_a_cuelist() {
  Rig r;
  r.scene(1, 400, fv(255, 10, 0, 0), fv(255, 20, 0, 0));
  r.scene(2, 400, fv(255, 30, 0, 0), fv(255, 40, 0, 0));
  Scene &solo = r.scene(3, 0, fv(0, 0, 0, 0), fv(0, 0, 0, 0));
  solo.lights = {{2, fv(77, 0, 0, 9)}};
  for (uint16_t id : {1, 2}) {
    Cue c;
    c.sceneId = id;
    r.show.lists[0].cues.push_back(c);
  }
  TEST_ASSERT_TRUE(r.pb.cueGo());
  TEST_ASSERT_TRUE(r.pb.cueGo());  // cue 2
  r.run(500);
  TEST_ASSERT_EQUAL(1, r.pb.currentCue());
  TEST_ASSERT_EQUAL(Playback::kListOwner | 1, r.pb.owner(1));
  r.pb.goScene(3);  // light 2 now belongs to scene 3
  r.run(50);
  TEST_ASSERT_TRUE(r.pb.releaseList(1));
  TEST_ASSERT_EQUAL(-1, r.pb.currentCue());
  r.run(200);
  TEST_ASSERT_TRUE(r.drv.last(1)->dim < 200);  // fading out over cue 2's 400 ms
  r.run(300);
  TEST_ASSERT_FALSE(r.pb.controls(1));
  TEST_ASSERT_TRUE(r.pb.controls(2));
  TEST_ASSERT_EQUAL(77, r.drv.last(2)->dim);
  TEST_ASSERT_TRUE(r.pb.cueGo());  // cue 1 again
  r.run(500);
  TEST_ASSERT_EQUAL(0, r.pb.currentCue());
  TEST_ASSERT_EQUAL(10, r.drv.last(1)->r);
  TEST_ASSERT_FALSE(r.pb.releaseList(5));  // no such list
  // Release All still lets everything go, owners too
  r.pb.release();
  TEST_ASSERT_EQUAL(0, r.pb.owner(1));
  TEST_ASSERT_EQUAL(0, r.pb.owner(2));
}

// 0.30.0: a scene's number changes, and everything that used it follows
void test_renumber_a_scene() {
  Rig r;
  r.scene(4, 0, fv(255, 1, 0, 0), fv(255, 2, 0, 0));
  r.scene(5, 0, fv(255, 3, 0, 0), fv(255, 4, 0, 0));
  Cue c;
  c.sceneId = 4;
  r.show.lists[0].cues.push_back(c);
  ScheduleEvent ev;
  ev.look = 4;
  r.show.schedule = {ev};
  r.show.powerUpScene = 4;
  r.pb.goScene(4);
  r.run(20);
  TEST_ASSERT_TRUE(Playback::Renumber::Taken == r.pb.renumberScene(4, 5));
  TEST_ASSERT_TRUE(Playback::Renumber::Bad == r.pb.renumberScene(4, 0));
  TEST_ASSERT_TRUE(Playback::Renumber::Bad == r.pb.renumberScene(4, 1000));
  TEST_ASSERT_TRUE(Playback::Renumber::NoScene == r.pb.renumberScene(9, 1));
  TEST_ASSERT_TRUE(Playback::Renumber::Done == r.pb.renumberScene(4, 1));
  TEST_ASSERT_EQUAL(1, r.show.scenes[0].id);  // kept in order of number
  TEST_ASSERT_EQUAL(5, r.show.scenes[1].id);
  TEST_ASSERT_EQUAL(1, r.show.lists[0].cues[0].sceneId);
  TEST_ASSERT_EQUAL(1, r.show.schedule[0].look);
  TEST_ASSERT_EQUAL(1, r.show.powerUpScene);
  TEST_ASSERT_EQUAL(1, r.pb.owner(1));  // what's on stage is scene 1 now: its Release works
  TEST_ASSERT_TRUE(r.pb.releaseScene(1, 0));
  r.run(20);
  TEST_ASSERT_FALSE(r.pb.controls(1));
  // the show still saves and loads with the new number
  Show back;
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(showFromJson(showToJson(r.show), back, err), err.c_str());
  TEST_ASSERT_EQUAL(1, back.lists[0].cues[0].sceneId);
  TEST_ASSERT_TRUE(Playback::Renumber::Done == r.pb.renumberScene(5, 5));  // its own number: nothing to do
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_release_a_scene);
  RUN_TEST(test_release_then_go_again_and_the_programmer);
  RUN_TEST(test_release_a_cuelist);
  RUN_TEST(test_renumber_a_scene);
  RUN_TEST(test_schedule_not_run_twice_over_a_leader_change);
  RUN_TEST(test_a_failure_at_any_allocation_is_caught);
  RUN_TEST(test_show_json_ct_gm);
  RUN_TEST(test_show_json_round_trip_and_checks);
  RUN_TEST(test_live_value_drives_light);
  RUN_TEST(test_scene_fades);
  RUN_TEST(test_network_takes_over_and_gives_back);
  RUN_TEST(test_release_holds_look_and_hands_back);
  RUN_TEST(test_cue_list_go_back_delay_follow);
  RUN_TEST(test_cue_lists_run_independently);
  RUN_TEST(test_schedule);
  RUN_TEST(test_record_captures_output);
  RUN_TEST(test_delete_scene_removes_its_cues);
  RUN_TEST(test_set_scene_changes_only_that_look);
  RUN_TEST(test_master_and_park);
  RUN_TEST(test_programmer_over_looks_clear_edit_update);
  RUN_TEST(test_go_fires_one_shot_effects);
  RUN_TEST(test_clip_utf8);
  RUN_TEST(test_recorded_long_name_still_loads);
  RUN_TEST(test_show_with_long_names_loads_shortened);
  RUN_TEST(test_no_memory_never_gives_part_of_a_show_or_settings);
  RUN_TEST(test_record_as_new_never_replaces_a_look);
  RUN_TEST(test_stale_show_is_not_taken);
  RUN_TEST(test_clear_makes_no_light_states);
  RUN_TEST(test_json_text_needs_one_block_or_gives_nothing);
  RUN_TEST(test_effect_name_of_an_unknown_effect);
  RUN_TEST(test_schedule_catches_up_a_missed_minute);
  RUN_TEST(test_a_look_recalled_wakes_a_sleeping_light);
  RUN_TEST(test_deleting_a_look_keeps_the_cue_list_in_place);
  RUN_TEST(test_updating_a_look_off_stage_keeps_the_stage);
  RUN_TEST(test_schedule_clear_all_stops_effects_and_parks);
  return UNITY_END();
}
