// Pairing manager: discovery, pairing-window timing, provision sending, auto-pair and ID allocation.
#include <unity.h>

#include "../fakes.h"
#include "aether/brmesh_driver.h"
#include "aether/pairing.h"

using namespace aether;

static const uint8_t KEY[4] = {'2', '9', '0', '7'};
static const uint8_t DEV1[6] = {0xe8, 0x70, 0x72, 0x88, 0x9d, 0xd4};
static const uint8_t DEV2[6] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06};

struct Rig {
  FakeClock clock;
  FakeAdvertiser adv;
  FakeScanner scanner;
  CaptureSink log;
  BrMeshDriver drv{adv, clock};
  Pairing pairing{drv, scanner, clock, log};
  Rig() {
    adv.clock = &clock;
    drv.begin();
    drv.setMeshKey(KEY);
    pairing.tunables().wakeIntervalMs = 0;  // keep the air quiet unless a test wants wakes
  }
  void run(uint32_t ms) {
    for (uint32_t i = 0; i < ms; i++) {
      pairing.tick();
      drv.tick();
      clock.ms++;
    }
  }
  bool logged(const char *s) const { return log.text.find(s) != std::string::npos; }
};

void setUp() {}
void tearDown() {}

void test_seen_and_gone_measure_window() {
  Rig r;
  r.pairing.startScan();
  for (int i = 0; i < 8; i++) {  // advertising for ~700 ms
    r.scanner.identity(DEV1, -55);
    r.run(100);
  }
  TEST_ASSERT_EQUAL(1, r.pairing.bulbs().size());
  TEST_ASSERT_TRUE(r.logged("SEEN #0 dev=e87072889dd4"));
  r.run(6000);  // silent past goneMs
  TEST_ASSERT_TRUE(r.logged("GONE dev=e87072889dd4"));
  TEST_ASSERT_TRUE(r.logged("advertised_ms=700 heard=8"));

  r.scanner.identity(DEV1);  // power-cycled: a new window
  r.run(10);
  TEST_ASSERT_TRUE(r.logged("BACK dev=e87072889dd4"));
  TEST_ASSERT_EQUAL(1, r.pairing.bulbs().size());
}

void test_ignores_non_identity_adverts() {
  Rig r;
  r.pairing.startScan();
  ScanResult x;
  x.mfr[0] = 0xf0, x.mfr[1] = 0xff;
  x.mfrLen = 26;  // a normal command packet
  r.scanner.pending.push_back(x);
  r.run(10);
  TEST_ASSERT_EQUAL(0, r.pairing.bulbs().size());
}

void test_pair_sends_provisions_then_reports() {
  Rig r;
  r.pairing.tunables().pairDurationMs = 1000;
  r.pairing.tunables().pairIntervalMs = 250;
  r.pairing.startScan();
  r.scanner.identity(DEV1);
  r.run(10);
  TEST_ASSERT_TRUE(r.pairing.pair(0, 1));
  r.run(1100);
  TEST_ASSERT_EQUAL(4, r.adv.started.size());  // every 250 ms for 1 s
  // each one is the provision packet for this bulb, ID 1, group 1, our key (seq differs, so decode
  // isn't needed: compare against the encoder with the same sequence numbers)
  fastcon::Encoder e;
  uint8_t p[fastcon::kPayloadSize], adv[fastcon::kMaxAdvSize];
  e.setSequence(0);
  e.encodeProvision(DEV1, 1, 1, KEY, p);
  const size_t n = fastcon::Encoder::buildAdv(p, sizeof(p), adv);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(adv, r.adv.started[0].data.data(), n);
  TEST_ASSERT_TRUE(r.logged("PAIR end dev=e87072889dd4 light=1 sent=4 still_advertising=no"));
  TEST_ASSERT_EQUAL(1, r.pairing.pairedIds().size());
  TEST_ASSERT_FALSE(r.pairing.bulbs()[0].unsure);
}

void test_still_advertising_reported() {
  Rig r;
  r.pairing.tunables().pairDurationMs = 1000;
  r.pairing.startScan();
  r.scanner.identity(DEV1);
  r.run(10);
  r.pairing.pair(0, 1);
  for (int i = 0; i < 11; i++) {
    r.scanner.identity(DEV1);
    r.run(100);
  }
  TEST_ASSERT_TRUE(r.logged("still_advertising=yes"));
  // A-105: it may not have taken the key. Still added (whether a bulb that took it stops is yet to
  // be seen on real bulbs), and flagged for the page
  TEST_ASSERT_TRUE(r.pairing.bulbs()[0].unsure);
  TEST_ASSERT_EQUAL(1, r.pairing.pairedIds().size());
  TEST_ASSERT_TRUE(r.logged("WARN light 1 may not have taken the key"));
}

// A-106: a bulb whose run ended, then went quiet and advertised again (power-cycled nearer the
// node) is paired again as the same light; it used to be ignored until the node restarted
void test_a_bulb_heard_again_is_paired_again() {
  Rig r;
  r.pairing.tunables().pairDurationMs = 1000;
  r.pairing.tunables().goneMs = 500;
  r.pairing.setAutoPair(true);
  r.pairing.startScan();
  r.scanner.identity(DEV1);
  r.run(1100);
  TEST_ASSERT_EQUAL(1, r.pairing.pairedIds().size());
  const size_t sent = r.adv.started.size();
  TEST_ASSERT_TRUE(sent >= 4);
  r.run(1000);
  TEST_ASSERT_TRUE(r.logged("GONE dev=e87072889dd4"));
  TEST_ASSERT_EQUAL(sent, r.adv.started.size());
  r.scanner.identity(DEV1);
  r.run(1100);
  TEST_ASSERT_TRUE(r.logged("BACK dev=e87072889dd4"));
  TEST_ASSERT_TRUE(r.adv.started.size() >= sent + 4);  // provisions again
  TEST_ASSERT_EQUAL(1, r.pairing.bulbs()[0].lightId);  // as light 1
  TEST_ASSERT_EQUAL(1, r.pairing.pairedIds().size());
  TEST_ASSERT_EQUAL(2, r.pairing.nextFreeId());
  // one that keeps advertising through its run and after (never quiet) isn't paired over and over
  Rig k;
  k.pairing.tunables().pairDurationMs = 1000;
  k.pairing.tunables().goneMs = 500;
  k.pairing.setAutoPair(true);
  k.pairing.startScan();
  for (int i = 0; i < 40; i++) {
    k.scanner.identity(DEV2);
    k.run(100);
  }
  TEST_ASSERT_EQUAL(4, k.adv.started.size());
  TEST_ASSERT_TRUE(k.pairing.bulbs()[0].unsure);
}

// A-149: a radio that won't listen: pairing isn't on (it showed pairing mode for 5 minutes,
// hearing nothing, and sent wake packets all the while)
void test_a_scan_the_radio_refuses() {
  Rig r;
  r.pairing.tunables().wakeIntervalMs = 100;
  r.scanner.refuse = true;
  TEST_ASSERT_FALSE(r.pairing.startScan());
  TEST_ASSERT_FALSE(r.pairing.scanning());
  r.run(1000);
  TEST_ASSERT_EQUAL(0, r.adv.started.size());
}

void test_pair_needs_key() {
  FakeClock clock;
  FakeAdvertiser adv;
  FakeScanner scanner;
  CaptureSink log;
  BrMeshDriver drv(adv, clock);
  Pairing pairing(drv, scanner, clock, log);
  pairing.startScan();
  scanner.identity(DEV1);
  pairing.tick();
  TEST_ASSERT_FALSE(pairing.pair(0, 1));
  TEST_ASSERT_EQUAL(0, pairing.pairAll());
}

void test_pair_all_assigns_next_free_ids() {
  Rig r;
  r.pairing.setUsedIds({1, 2, 4});
  r.pairing.startScan();
  r.scanner.identity(DEV1);
  r.scanner.identity(DEV2);
  r.run(10);
  TEST_ASSERT_EQUAL(2, r.pairing.pairAll());
  TEST_ASSERT_EQUAL(3, r.pairing.bulbs()[0].lightId);
  TEST_ASSERT_EQUAL(5, r.pairing.bulbs()[1].lightId);
  TEST_ASSERT_EQUAL(0, r.pairing.pairAll());  // already pairing
}

void test_pair_rejects_taken_id() {
  Rig r;
  r.pairing.setUsedIds({1});
  r.pairing.startScan();
  r.scanner.identity(DEV1);
  r.run(10);
  TEST_ASSERT_FALSE(r.pairing.pair(0, 1));
  TEST_ASSERT_TRUE(r.pairing.pair(0, 2));
}

void test_autopair() {
  Rig r;
  r.pairing.setAutoPair(true);
  r.pairing.startScan();
  r.scanner.identity(DEV2);
  r.run(10);
  TEST_ASSERT_TRUE(r.pairing.bulbs()[0].pairing);
  TEST_ASSERT_EQUAL(1, r.pairing.bulbs()[0].lightId);
}

// A bulb already paired as a light advertises after every power-up as well. Pairing it again
// gave it the next free ID and left its light dark: it's left alone, as the light it is.
void test_already_paired_bulb_is_left_alone() {
  Rig r;
  r.pairing.setUsedIds({3});
  // DEV1 is light 3, by its full code (advert bytes, then device ID)
  r.pairing.setKnownBulbs({{"4e5b7a99a1a8e87072889dd4", 3}});
  r.pairing.setAutoPair(true);
  r.pairing.startScan();
  r.scanner.identity(DEV1);
  r.scanner.identity(DEV2);
  r.run(10);
  TEST_ASSERT_EQUAL(2, r.pairing.bulbs().size());
  const SeenBulb &a = r.pairing.bulbs()[0];
  TEST_ASSERT_TRUE(a.known);
  TEST_ASSERT_FALSE(a.pairing);
  TEST_ASSERT_EQUAL(3, a.lightId);
  TEST_ASSERT_TRUE(r.logged("(light 3, already paired)"));
  // the new one is paired, with the first free ID (3 is taken)
  TEST_ASSERT_TRUE(r.pairing.bulbs()[1].pairing);
  TEST_ASSERT_EQUAL(1, r.pairing.bulbs()[1].lightId);
  // power-cycled: still left alone
  r.run(6000);
  r.scanner.identity(DEV1);
  r.run(10);
  TEST_ASSERT_FALSE(r.pairing.bulbs()[0].pairing);
  // and pair all passes it over
  TEST_ASSERT_EQUAL(0, r.pairing.pairAll());
  TEST_ASSERT_FALSE(r.pairing.bulbs()[0].pairing);
}

// Lights paired before 0.38.0 have the advert's bytes alone (12 digits): they match on those
void test_older_code_matches_on_advert_bytes() {
  Rig r;
  r.pairing.setKnownBulbs({{"4E5B7A99A1A8", 7}});  // (case doesn't matter)
  r.pairing.startScan();
  r.scanner.identity(DEV1);
  r.run(10);
  TEST_ASSERT_TRUE(r.pairing.bulbs()[0].known);
  TEST_ASSERT_EQUAL(7, r.pairing.bulbs()[0].lightId);
  // a full code with another device ID isn't this bulb
  Rig q;
  q.pairing.setKnownBulbs({{"4e5b7a99a1a8010203040506", 7}});
  q.pairing.startScan();
  q.scanner.identity(DEV1);
  q.run(10);
  TEST_ASSERT_FALSE(q.pairing.bulbs()[0].known);
  TEST_ASSERT_EQUAL(0, q.pairing.bulbs()[0].lightId);
}

// Asked for (a bulb that was reset): paired again as the same light, and a manual pair keeps it
// on its own ID whatever ID it was asked for
void test_pair_again_keeps_the_light() {
  Rig r;
  r.pairing.tunables().pairDurationMs = 1000;
  r.pairing.setUsedIds({3});
  r.pairing.setKnownBulbs({{"4e5b7a99a1a8e87072889dd4", 3}});
  r.pairing.startScan();
  r.scanner.identity(DEV1);
  r.run(10);
  TEST_ASSERT_FALSE(r.pairing.pairAgain(4));  // not a light being heard
  TEST_ASSERT_TRUE(r.pairing.pairAgain(3));
  TEST_ASSERT_TRUE(r.pairing.bulbs()[0].pairing);
  TEST_ASSERT_EQUAL(3, r.pairing.bulbs()[0].lightId);
  r.run(1100);
  TEST_ASSERT_EQUAL(1, r.pairing.pairedIds().size());
  TEST_ASSERT_EQUAL(3, r.pairing.pairedIds()[0]);
  TEST_ASSERT_EQUAL_STRING("4e5b7a99a1a8e87072889dd4", r.pairing.bulbCode(3).c_str());
  TEST_ASSERT_TRUE(r.pairing.pair(0, 9));
  TEST_ASSERT_EQUAL(3, r.pairing.bulbs()[0].lightId);
}

// Its light deleted, a bulb is a new one again
void test_deleted_light_makes_a_new_bulb() {
  Rig r;
  r.pairing.setKnownBulbs({{"4e5b7a99a1a8e87072889dd4", 3}});
  r.pairing.startScan();
  r.scanner.identity(DEV1);
  r.run(10);
  TEST_ASSERT_TRUE(r.pairing.bulbs()[0].known);
  r.pairing.setKnownBulbs({});
  TEST_ASSERT_FALSE(r.pairing.bulbs()[0].known);
  TEST_ASSERT_EQUAL(0, r.pairing.bulbs()[0].lightId);
  TEST_ASSERT_EQUAL(1, r.pairing.pairAll());
}

void test_wake_sent_while_scanning() {
  Rig r;
  r.pairing.tunables().wakeIntervalMs = 500;
  r.pairing.startScan();
  r.run(1100);
  TEST_ASSERT_EQUAL(3, r.adv.started.size());  // t = 0, 500, 1000
  r.pairing.stopScan();
  r.run(1000);
  TEST_ASSERT_EQUAL(3, r.adv.started.size());
}

void test_raw_alternates_with_light_commands() {
  Rig r;
  uint8_t p[fastcon::kPayloadSize] = {0};
  for (int i = 0; i < 3; i++) r.drv.sendRaw(p);
  r.drv.send(1, LightCommand::on(1), true);
  r.drv.send(2, LightCommand::on(1), true);
  r.run(400);
  TEST_ASSERT_EQUAL(5, r.adv.started.size());
  // raw, light, raw, light, raw: lights aren't held up behind a pairing run
  TEST_ASSERT_TRUE(r.adv.started[1].data != r.adv.started[0].data);
  TEST_ASSERT_TRUE(r.adv.started[2].data == r.adv.started[0].data);
  TEST_ASSERT_TRUE(r.adv.started[3].data != r.adv.started[0].data);
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_seen_and_gone_measure_window);
  RUN_TEST(test_ignores_non_identity_adverts);
  RUN_TEST(test_pair_sends_provisions_then_reports);
  RUN_TEST(test_still_advertising_reported);
  RUN_TEST(test_a_bulb_heard_again_is_paired_again);
  RUN_TEST(test_a_scan_the_radio_refuses);
  RUN_TEST(test_pair_needs_key);
  RUN_TEST(test_pair_all_assigns_next_free_ids);
  RUN_TEST(test_pair_rejects_taken_id);
  RUN_TEST(test_autopair);
  RUN_TEST(test_already_paired_bulb_is_left_alone);
  RUN_TEST(test_older_code_matches_on_advert_bytes);
  RUN_TEST(test_pair_again_keeps_the_light);
  RUN_TEST(test_deleted_light_makes_a_new_bulb);
  RUN_TEST(test_wake_sent_while_scanning);
  RUN_TEST(test_raw_alternates_with_light_commands);
  return UNITY_END();
}
