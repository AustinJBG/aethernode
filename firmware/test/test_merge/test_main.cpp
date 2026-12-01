// Merge engine: priority, LTP/HTP, per-address priority, timeout, crossfade, hold last look,
// park, grand master and blackout.
#include <unity.h>

#include <cstdlib>
#include <new>
#include <vector>

#include "../fakes.h"
#include "aether/merge.h"
#include "aether/patch.h"

using namespace aether;

// Every heap allocation in this program is counted (A-42: per-packet ones fail on a fragmented
// heap, and nothing catches std::bad_alloc on the node: it restarts)
static size_t g_news = 0;
void *operator new(size_t n) {
  g_news++;
  if (void *p = std::malloc(n ? n : 1)) return p;
  throw std::bad_alloc();
}
void operator delete(void *p) noexcept { std::free(p); }
void operator delete(void *p, size_t) noexcept { std::free(p); }

void setUp() {}
void tearDown() {}

static SourceId cid(uint8_t n) {
  SourceId s;
  s.bytes[0] = 'C';
  s.bytes[1] = n;
  return s;
}

struct Rig {
  FakeClock clock;
  Patch patch;
  Merger merger{clock, patch};
  std::vector<uint8_t> u = std::vector<uint8_t>(512, 0);
  Rig() {
    patch.autoAddress({1, 2}, 1, 1, Personality::Ch5);
    merger.config().crossfadeMs = 0;  // snap unless a test wants a crossfade
    merger.resize();
  }
  // fixture 0 = channels 1-5, fixture 1 = 6-10
  void set(size_t fixture, uint8_t dim, uint8_t r, uint8_t g = 0, uint8_t b = 0) {
    u[fixture * 5] = dim, u[fixture * 5 + 1] = r, u[fixture * 5 + 2] = g, u[fixture * 5 + 3] = b;
  }
  void sacn(uint8_t who, uint8_t prio, const char *name = "src") {
    merger.onUniverse(cid(who), SourceKind::Sacn, name, 1, prio, u.data(), u.size());
  }
  void step(uint32_t ms) {
    clock.ms += ms;
    merger.tick();
  }
  const FixtureValues &out(size_t f) const { return merger.output(f); }
};

void test_highest_priority_wins_per_fixture() {
  Rig r;
  r.set(0, 255, 10);
  r.sacn(1, 100, "onyx");
  r.set(0, 255, 20);
  r.sacn(2, 120, "app");
  r.step(1);
  TEST_ASSERT_EQUAL(20, r.out(0).r);
  TEST_ASSERT_EQUAL_STRING("app", r.merger.controller(0));
}

void test_ltp_at_equal_priority() {
  Rig r;
  r.set(0, 255, 10);
  r.sacn(1, 100, "a");
  r.step(10);
  r.set(0, 255, 30);
  r.sacn(2, 100, "b");  // changed more recently
  r.step(10);
  TEST_ASSERT_EQUAL(30, r.out(0).r);
  r.set(0, 255, 10);  // a resends the same values: not a change, b keeps control
  r.sacn(1, 100, "a");
  r.step(10);
  TEST_ASSERT_EQUAL_STRING("b", r.merger.controller(0));
  r.set(0, 255, 50);  // a changes: a wins
  r.sacn(1, 100, "a");
  r.step(10);
  TEST_ASSERT_EQUAL(50, r.out(0).r);
}

void test_htp_dimmer_option() {
  Rig r;
  r.merger.config().htpDimmer = true;
  r.set(0, 200, 10);
  r.sacn(1, 100);
  r.step(10);
  r.set(0, 50, 99);
  r.sacn(2, 100);
  r.step(10);
  TEST_ASSERT_EQUAL(200, r.out(0).dim);  // highest dimmer
  TEST_ASSERT_EQUAL(99, r.out(0).r);     // colour from the latest change
}

void test_timeout_falls_through_then_holds() {
  Rig r;
  r.set(0, 255, 10);
  r.sacn(1, 100, "low");
  r.set(0, 255, 20);
  r.sacn(2, 150, "high");
  r.step(1);
  TEST_ASSERT_EQUAL(20, r.out(0).r);
  // high goes silent; low keeps sending
  for (int i = 0; i < 30; i++) {
    r.set(0, 255, 10);
    r.sacn(1, 100, "low");
    r.step(100);
  }
  TEST_ASSERT_EQUAL(10, r.out(0).r);
  TEST_ASSERT_EQUAL_STRING("low", r.merger.controller(0));
  // everyone silent: hold the last look
  r.step(3000);
  TEST_ASSERT_EQUAL(10, r.out(0).r);
  TEST_ASSERT_EQUAL(255, r.out(0).dim);
  TEST_ASSERT_EQUAL_STRING("", r.merger.controller(0));
  TEST_ASSERT_EQUAL(0, r.merger.activeSources());
}

void test_stream_terminated_drops_at_once() {
  Rig r;
  r.set(0, 255, 10);
  r.sacn(1, 100);
  r.set(0, 255, 20);
  r.sacn(2, 150);
  r.step(1);
  r.merger.onTerminated(cid(2));
  r.step(1);
  TEST_ASSERT_EQUAL(10, r.out(0).r);
}

void test_crossfade_on_handover() {
  Rig r;
  r.merger.config().crossfadeMs = 1000;
  r.set(0, 255, 0);
  r.sacn(1, 100);
  r.step(1000);  // first control fades up from the power-up state
  r.step(1);
  TEST_ASSERT_EQUAL(0, r.out(0).r);
  r.set(0, 255, 200);
  r.sacn(2, 150);
  r.step(1);    // takeover starts the crossfade
  r.step(500);  // halfway
  TEST_ASSERT_TRUE(r.out(0).r > 80 && r.out(0).r < 120);
  r.sacn(2, 150);
  r.step(600);
  TEST_ASSERT_EQUAL(200, r.out(0).r);
}

void test_park_snaps_and_release_crossfades() {
  // A local source taking over by its own change snaps (it has its own fades); falling back to
  // the console after it's released crossfades
  Rig r;
  r.merger.config().crossfadeMs = 1000;
  r.set(0, 255, 0);
  r.sacn(1, 100);
  r.step(1100);
  FixtureValues red;
  red.dim = 255, red.r = 200;
  r.merger.setDirect(SourceKind::Park, 0, red);
  r.step(1);
  TEST_ASSERT_EQUAL(200, r.out(0).r);  // at once
  r.merger.releaseDirect(SourceKind::Park, 0);
  r.sacn(1, 100);
  r.step(1);    // the console takes back over: crossfade starts
  r.step(500);
  TEST_ASSERT_TRUE(r.out(0).r > 80 && r.out(0).r < 120);  // halfway back
  r.sacn(1, 100);
  r.step(600);
  TEST_ASSERT_EQUAL(0, r.out(0).r);
}

void test_merged_is_before_grand_master() {
  Rig r;
  r.set(0, 200, 10);
  r.sacn(1, 100);
  r.merger.setGrandMaster(128);
  r.step(1);
  TEST_ASSERT_EQUAL(200, r.merger.merged(0).dim);
  TEST_ASSERT_EQUAL(100, r.out(0).dim);
}

void test_per_address_priority() {
  Rig r;
  std::vector<uint8_t> pap(512, 0);
  pap[0] = 0;    // fixture 0: source 2 not controlling it
  pap[5] = 180;  // fixture 1: source 2 at 180
  r.merger.onPerAddressPriority(cid(2), 1, pap.data(), pap.size());
  r.set(0, 255, 1);
  r.set(1, 255, 1);
  r.sacn(1, 100, "base");
  r.set(0, 255, 2);
  r.set(1, 255, 2);
  r.sacn(2, 100, "pap");
  r.step(1);
  TEST_ASSERT_EQUAL(1, r.out(0).r);  // pap source ignored here (priority 0)
  TEST_ASSERT_EQUAL(2, r.out(1).r);  // and wins here (180 > 100)
}

void test_park_overrides_and_master_after_merge() {
  Rig r;
  r.set(0, 255, 10);
  r.sacn(1, 200);
  FixtureValues park{255, 0, 0, 255, 0};
  r.merger.setDirect(SourceKind::Park, 0, park);
  r.step(1);
  TEST_ASSERT_EQUAL(255, r.out(0).b);
  TEST_ASSERT_TRUE(r.merger.parked(0));
  r.merger.setGrandMaster(128);
  r.step(1);
  TEST_ASSERT_EQUAL(128, r.out(0).dim);  // master covers park too
  r.merger.setBlackout(true);
  r.step(1);
  TEST_ASSERT_EQUAL(0, r.out(0).dim);
  r.merger.setBlackout(false);
  r.merger.releaseDirect(SourceKind::Park, 0);
  r.sacn(1, 200);
  r.step(1);
  TEST_ASSERT_EQUAL(10, r.out(0).r);
  TEST_ASSERT_FALSE(r.merger.parked(0));
}

void test_playback_below_network_and_no_timeout() {
  Rig r;
  FixtureValues look{255, 7, 0, 0, 0};
  r.merger.setDirect(SourceKind::Playback, 0, look);
  r.step(10000);  // playback never times out
  TEST_ASSERT_EQUAL(7, r.out(0).r);
  r.set(0, 255, 99);
  r.sacn(1, 100);
  r.step(1);
  TEST_ASSERT_EQUAL(99, r.out(0).r);  // console takes over as soon as it sends
  r.step(3000);                       // console stops: back to playback
  TEST_ASSERT_EQUAL(7, r.out(0).r);
}

void test_artnet_uses_configured_priority() {
  Rig r;
  r.set(0, 255, 5);
  const uint8_t ip[4] = {10, 0, 0, 9};
  r.merger.onUniverse(SourceId::fromIp(ip), SourceKind::ArtNet, "artnet", 1, 0, r.u.data(), r.u.size());
  r.set(0, 255, 6);
  r.sacn(1, 90);
  r.step(1);
  TEST_ASSERT_EQUAL(5, r.out(0).r);  // Art-Net at 100 beats sACN at 90
}

void test_source_limit() {
  Rig r;
  for (uint8_t i = 0; i < Merger::kNetSources + 3; i++) {
    r.set(0, 255, i);
    r.sacn(i, 100);
  }
  r.step(1);
  TEST_ASSERT_EQUAL(Merger::kNetSources, r.merger.activeSources());
  TEST_ASSERT_EQUAL_UINT32(3, r.merger.refusedPackets());
}

// A-73: senders filling the network slots don't lock out park, Flash or local playback
void test_local_sources_beyond_a_full_network() {
  Rig r;
  for (uint8_t i = 0; i < Merger::kNetSources + 2; i++) {
    r.set(0, 255, 10);
    r.sacn(i, 100);
  }
  FixtureValues park;
  park.dim = 255, park.r = 77;
  r.merger.setDirect(SourceKind::Park, 0, park);
  FixtureValues look;
  look.dim = 255, look.b = 50;
  r.merger.setDirect(SourceKind::Playback, 1, look);
  FixtureValues white;
  white.dim = 255, white.w = 255;
  r.merger.setDirect(SourceKind::Identify, 1, white);
  r.step(1);
  TEST_ASSERT_EQUAL(Merger::kNetSources + 3, r.merger.activeSources());
  TEST_ASSERT_TRUE(r.merger.parked(0));
  TEST_ASSERT_EQUAL(77, r.out(0).r);
  TEST_ASSERT_EQUAL(255, r.out(1).w);  // Flash over the rest
  r.merger.releaseAll(SourceKind::Identify);
  r.step(3000);  // the network sources time out: the local look shows
  TEST_ASSERT_EQUAL(50, r.out(1).b);
}

// A-128: a stream-terminated packet whose CID looks like a fixed tag drops nothing local
void test_terminated_drops_only_its_sacn_source() {
  Rig r;
  FixtureValues park;
  park.dim = 255, park.r = 77;
  r.merger.setDirect(SourceKind::Park, 0, park);
  FixtureValues look;
  look.dim = 255, look.g = 40;
  r.merger.setDirect(SourceKind::Playback, 1, look);
  r.step(1);
  r.merger.onTerminated(SourceId::fixed(static_cast<uint8_t>(SourceKind::Park)));
  r.merger.onTerminated(SourceId::fixed(static_cast<uint8_t>(SourceKind::Playback)));
  r.step(1);
  TEST_ASSERT_TRUE(r.merger.parked(0));
  TEST_ASSERT_EQUAL(77, r.out(0).r);
  TEST_ASSERT_EQUAL(40, r.out(1).g);
  // and a real sACN source does go
  r.set(1, 255, 0, 0, 0);
  r.sacn(5, 150);
  r.step(1);
  TEST_ASSERT_EQUAL(0, r.out(1).g);
  r.merger.onTerminated(cid(5));
  r.step(1);
  TEST_ASSERT_EQUAL(40, r.out(1).g);
}

// A-127: a sender that leaves its name blank still controls the lights
void test_a_source_with_no_name() {
  Rig r;
  r.set(0, 200, 10);
  r.sacn(1, 100, "");
  r.step(1);
  TEST_ASSERT_TRUE(r.merger.controlled(0));
  TEST_ASSERT_EQUAL_STRING("(unnamed)", r.merger.controller(0));
}

// A-130: a look left unchanged for weeks still loses to a newer change at the same priority
void test_latest_change_wins_after_weeks() {
  Rig r;
  r.merger.config().playbackPriority = 100;
  FixtureValues look;
  look.dim = 255, look.r = 30;
  r.merger.setDirect(SourceKind::Playback, 0, look);
  r.step(1);
  TEST_ASSERT_EQUAL(30, r.out(0).r);
  r.clock.ms += 25u * 86400000u;  // 25 days
  r.set(0, 255, 90);
  r.sacn(1, 100);
  r.step(1);
  TEST_ASSERT_EQUAL(90, r.out(0).r);
}

void test_submaster_and_effects_after_merge() {
  Rig r;
  r.set(0, 200, 10);
  r.set(1, 200, 20);
  r.sacn(1, 100);
  r.merger.setSubmaster(0, 128);
  r.step(1);
  TEST_ASSERT_EQUAL(200, r.merger.merged(0).dim);
  TEST_ASSERT_EQUAL(100, r.out(0).dim);  // 200 x 128/255
  TEST_ASSERT_EQUAL(200, r.out(1).dim);
  r.merger.setGrandMaster(128);
  r.step(1);
  TEST_ASSERT_EQUAL(50, r.out(0).dim);  // both masters
  r.merger.setGrandMaster(255);
  r.merger.setSubmaster(0, 255);
  // A strobe on light 2 (fixture 1): on for the first half of each 1 s cycle, off for the second
  Effects fx;
  EffectSpec sp;
  sp.type = EffectType::Strobe;
  sp.lights = {2};
  sp.periodMs = 1000;
  TEST_ASSERT_NOT_EQUAL(0, fx.start(sp, r.clock.ms));
  r.merger.setEffects(&fx);
  r.step(100);
  TEST_ASSERT_EQUAL(200, r.out(1).dim);
  r.step(500);
  TEST_ASSERT_EQUAL(0, r.out(1).dim);
  TEST_ASSERT_EQUAL(200, r.merger.merged(1).dim);  // the look underneath is untouched
  TEST_ASSERT_EQUAL(200, r.out(0).dim);            // light 1 isn't in it
  fx.stopAll();
  r.step(1);
  TEST_ASSERT_EQUAL(200, r.out(1).dim);
}

// A-75: an effect keeps its phase however long it has run, and over the clock's wrap
void test_effects_keep_time_for_days() {
  EffectSpec sp;
  sp.lights = {1};
  sp.periodMs = 100;
  sp.type = EffectType::Breathe;
  sp.size = 255;
  auto level = [&](Effects &fx, uint32_t at) {
    FixtureValues v;
    v.dim = 255;
    fx.apply(1, v, at);
    return v.dim;
  };
  Effects old, fresh;
  old.start(sp, 0);
  fresh.start(sp, 0);
  const uint32_t days10 = 10u * 86400000u;  // a whole number of cycles
  TEST_ASSERT_EQUAL(level(fresh, 25), level(old, days10 + 25));
  TEST_ASSERT_EQUAL(level(fresh, 50), level(old, days10 + 50));
  TEST_ASSERT_NOT_EQUAL(level(old, days10 + 25), level(old, days10 + 50));
  // past 2^31 ms and over the wrap: 2^32 + 50 ms after its start is 46 ms into a cycle
  Effects wrap, ref;
  wrap.start(sp, 0);
  level(wrap, 0x80000050u);
  ref.start(sp, 4);
  TEST_ASSERT_EQUAL(level(ref, 50), level(wrap, 50));
}

void test_effect_shapes() {
  Effects fx;
  EffectSpec sp;
  sp.lights = {1, 2};
  sp.periodMs = 1000;
  sp.type = EffectType::Chase;  // light 1 lit for the first half, light 2 for the second
  fx.start(sp, 0);
  FixtureValues a, b;
  a.dim = b.dim = 255;
  fx.apply(1, a, 100);
  fx.apply(2, b, 100);
  TEST_ASSERT_EQUAL(255, a.dim);
  TEST_ASSERT_EQUAL(0, b.dim);
  a.dim = b.dim = 255;
  fx.apply(1, a, 700);
  fx.apply(2, b, 700);
  TEST_ASSERT_EQUAL(0, a.dim);
  TEST_ASSERT_EQUAL(255, b.dim);
  fx.stopAll();
  sp.type = EffectType::Breathe;
  sp.lights = {1};
  sp.size = 255;
  fx.start(sp, 0);
  FixtureValues c;
  c.dim = 255;
  fx.apply(1, c, 0);
  TEST_ASSERT_EQUAL(0, c.dim);  // starts low
  c.dim = 255;
  fx.apply(1, c, 500);
  TEST_ASSERT_EQUAL(255, c.dim);  // peak at half a cycle
  fx.stopAll();
  sp.type = EffectType::Rainbow;
  fx.start(sp, 0);
  FixtureValues d;
  d.dim = 255;
  fx.apply(1, d, 0);
  TEST_ASSERT_EQUAL(255, d.r);
  TEST_ASSERT_EQUAL(0, d.b);
  EffectType t;
  TEST_ASSERT_TRUE(parseEffect("flicker", t));
  TEST_ASSERT_FALSE(parseEffect("wobble", t));
  for (int i = 0; i < 8; i++) fx.start(sp, 0);
  TEST_ASSERT_EQUAL(0, fx.start(sp, 0));  // eight at most
}

// A-42: a console's packets and its per-address priority packets take nothing from the heap once
// the source is in (a priority packet was a 512-byte block each time)
void test_repeated_packets_take_no_heap() {
  Rig r;
  std::vector<uint8_t> pap(512, 150);
  const char *name = "a console name past sixteen characters";
  for (int warm = 0; warm < 2; warm++) {
    r.set(0, 255, 1);
    r.sacn(1, 100, name);
    r.merger.onPerAddressPriority(cid(1), 1, pap.data(), pap.size());
    r.step(1);
  }
  const size_t before = g_news;
  for (int i = 0; i < 100; i++) {
    r.set(0, 255, static_cast<uint8_t>(i));
    pap[0] = static_cast<uint8_t>(100 + i);
    r.sacn(1, 100, name);
    r.merger.onPerAddressPriority(cid(1), 1, pap.data(), pap.size());
    r.step(1);
  }
  TEST_ASSERT_EQUAL_MESSAGE(0, g_news - before, "heap blocks taken by 100 packets");
  TEST_ASSERT_EQUAL(99, r.out(0).r);
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_repeated_packets_take_no_heap);
  RUN_TEST(test_highest_priority_wins_per_fixture);
  RUN_TEST(test_ltp_at_equal_priority);
  RUN_TEST(test_htp_dimmer_option);
  RUN_TEST(test_timeout_falls_through_then_holds);
  RUN_TEST(test_stream_terminated_drops_at_once);
  RUN_TEST(test_crossfade_on_handover);
  RUN_TEST(test_park_snaps_and_release_crossfades);
  RUN_TEST(test_merged_is_before_grand_master);
  RUN_TEST(test_per_address_priority);
  RUN_TEST(test_park_overrides_and_master_after_merge);
  RUN_TEST(test_playback_below_network_and_no_timeout);
  RUN_TEST(test_artnet_uses_configured_priority);
  RUN_TEST(test_source_limit);
  RUN_TEST(test_submaster_and_effects_after_merge);
  RUN_TEST(test_effect_shapes);
  RUN_TEST(test_local_sources_beyond_a_full_network);
  RUN_TEST(test_terminated_drops_only_its_sacn_source);
  RUN_TEST(test_a_source_with_no_name);
  RUN_TEST(test_latest_change_wins_after_weeks);
  RUN_TEST(test_effects_keep_time_for_days);
  return UNITY_END();
}
