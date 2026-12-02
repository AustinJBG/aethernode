// Updates: the feed setting is validated and shared across a cluster, an image names its board,
// and a new firmware is kept only once it has run properly. (The feed itself is read by the page
// since 0.26.0: its checks are in web/test/page-test.mjs.)
#include <unity.h>

#include <algorithm>
#include <string>

#include "aether/board_marker.h"
#include "aether/config.h"
#include "aether/ota_feed.h"
#include "aether/ota_trial.h"

using namespace aether;
using aether::ota_feed::validUrl;

void setUp() {}
void tearDown() {}

static void test_urls() {
  TEST_ASSERT_TRUE(validUrl("https://github.com/a/b/releases/latest/download/latest.json"));
  TEST_ASSERT_TRUE(validUrl("https://nas.example:8443/aethernode/latest.json"));
  TEST_ASSERT_FALSE(validUrl("http://nas.local/latest.json"));  // https only
  TEST_ASSERT_FALSE(validUrl("https://"));
  TEST_ASSERT_FALSE(validUrl("https:///x"));
  TEST_ASSERT_FALSE(validUrl("https://a b/x"));
  TEST_ASSERT_FALSE(validUrl("ftp://x/y"));
  TEST_ASSERT_FALSE(validUrl(""));

}

static void test_config_feed_setting() {
  NodeConfig c;
  TEST_ASSERT_EQUAL_STRING(kDefaultOtaFeed, c.otaFeed.c_str());
  TEST_ASSERT_FALSE(c.otaAutoCheck);
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson("{\"otaFeed\":\"https://nas.example/an/latest.json\",\"otaAutoCheck\":true}", c, err),
                           err.c_str());
  TEST_ASSERT_EQUAL_STRING("https://nas.example/an/latest.json", c.otaFeed.c_str());
  TEST_ASSERT_TRUE(c.otaAutoCheck);
  TEST_ASSERT_FALSE(applyConfigJson("{\"otaFeed\":\"http://nas.local/latest.json\"}", c, err));
  TEST_ASSERT_EQUAL_STRING("https://nas.example/an/latest.json", c.otaFeed.c_str());
  TEST_ASSERT_TRUE(applyConfigJson("{\"otaFeed\":\"\"}", c, err));  // empty: never look
  TEST_ASSERT_EQUAL_STRING("", c.otaFeed.c_str());

  // Stored and shared: a cluster checks the same feed
  c.otaFeed = "https://nas.example/an/latest.json";
  NodeConfig d;
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(configToJson(c, true), d, err), err.c_str());
  TEST_ASSERT_EQUAL_STRING(c.otaFeed.c_str(), d.otaFeed.c_str());
  NodeConfig m;
  TEST_ASSERT_TRUE_MESSAGE(applySharedConfigJson(sharedConfigJson(c), m, err), err.c_str());
  TEST_ASSERT_EQUAL_STRING(c.otaFeed.c_str(), m.otaFeed.c_str());
  TEST_ASSERT_TRUE(m.otaAutoCheck);
}

// A-54: the board an image is for is found as it's uploaded, in the pieces it arrives in, the
// marker split across two of them; an image with none (from before 0.21.0) has none
static board_marker::Finder scan(const std::string &img, size_t piece) {
  board_marker::Finder f;
  for (size_t at = 0; at < img.size(); at += piece)
    f.feed(reinterpret_cast<const uint8_t *>(img.data()) + at, std::min(piece, img.size() - at));
  return f;
}

static void test_board_marker() {
  std::string img(5000, 'Z');
  img.replace(1430, 25, std::string("AETHER-BOARD:wt32-eth01;", 24) + '\x01');  // across 1436
  board_marker::Finder f = scan(img, 1436);
  TEST_ASSERT_TRUE(f.found());
  TEST_ASSERT_EQUAL_STRING("wt32-eth01", f.board().c_str());
  TEST_ASSERT_TRUE(f.otherBoard("esp32dev"));
  TEST_ASSERT_FALSE(f.otherBoard("wt32-eth01"));
  TEST_ASSERT_FALSE(scan(std::string(5000, 'Z'), 1436).found());  // none: taken
  TEST_ASSERT_FALSE(scan(std::string(5000, 'Z'), 1436).otherBoard("esp32dev"));
  // the prefix alone (the finder's own copy in an image), or with no name, isn't a marker
  std::string bare = std::string("xxAETHER-BOARD:") + '\0' + "esp32dev;" + "AETHER-BOARD:;";
  TEST_ASSERT_FALSE(scan(bare, 7).found());
  // a start that breaks off, then the real one right after it
  board_marker::Finder g = scan("AETHER-BOAETHER-BOARD:esp32dev;", 1);
  TEST_ASSERT_TRUE(g.found());
  TEST_ASSERT_EQUAL_STRING("esp32dev", g.board().c_str());
  // the first marker counts
  TEST_ASSERT_EQUAL_STRING("esp32dev", scan("AETHER-BOARD:esp32dev;AETHER-BOARD:wt32-eth01;", 3).board().c_str());
}

// A-53: new firmware is kept for being on the network, not for running a minute; A-55: a trial
// for firmware that never became the boot image is dropped; A-121: a rollback that fails isn't
// recorded as done
void test_update_trial() {
  using namespace ota_trial;
  TEST_ASSERT_TRUE(check(kHealthyMs, false) == Verdict::Wait);  // a minute up, off the network: not yet
  TEST_ASSERT_TRUE(check(kHealthyMs - 1, true) == Verdict::Wait);
  TEST_ASSERT_TRUE(check(kHealthyMs, true) == Verdict::Keep);
  TEST_ASSERT_TRUE(check(kGiveUpMs - 1, false) == Verdict::Wait);
  TEST_ASSERT_TRUE(check(kGiveUpMs, false) == Verdict::Fail);  // five minutes off it: a failed boot
  TEST_ASSERT_TRUE(check(kGiveUpMs + 5, true) == Verdict::Keep);
  // an access point that opens after 10 minutes (its longest fallback) still gets its chance
  TEST_ASSERT_EQUAL(kGiveUpMs, giveUpAfter(30));
  TEST_ASSERT_TRUE(check(kGiveUpMs, false, giveUpAfter(600)) == Verdict::Wait);
  TEST_ASSERT_TRUE(check(600000 + 5000, true, giveUpAfter(600)) == Verdict::Keep);
  TEST_ASSERT_TRUE(check(giveUpAfter(600), false, giveUpAfter(600)) == Verdict::Fail);

  Stored s;
  TEST_ASSERT_TRUE(onBoot(s, "app1") == Boot::Normal);
  s.trial = true, s.slot = "app1";
  for (int i = 1; i <= kMaxBoots; i++) {  // three boots on trial, each counted
    TEST_ASSERT_TRUE(onBoot(s, "app1") == Boot::OnTrial);
    TEST_ASSERT_EQUAL(i, s.boots);
  }
  TEST_ASSERT_TRUE(onBoot(s, "app1") == Boot::RollBack);  // the fourth goes back
  afterRollBack(s, false);  // the switch failed: nothing is recorded as undone
  TEST_ASSERT_TRUE(s.trial);
  TEST_ASSERT_FALSE(s.rolled);
  afterRollBack(s, true);
  TEST_ASSERT_FALSE(s.trial);
  TEST_ASSERT_TRUE(s.rolled);
  TEST_ASSERT_TRUE(onBoot(s, "app0") == Boot::Normal);

  // the power went after the trial was set and before the new image was taken: the old firmware
  // boots from the other slot, and the trial isn't held against it
  Stored t;
  t.trial = true, t.slot = "app1";
  TEST_ASSERT_TRUE(onBoot(t, "app0") == Boot::Stale);
  TEST_ASSERT_FALSE(t.trial);
  TEST_ASSERT_TRUE(onBoot(t, "app0") == Boot::Normal);
  // a trial set by older firmware names no slot: it counts wherever it boots
  Stored o;
  o.trial = true;
  TEST_ASSERT_TRUE(onBoot(o, "app0") == Boot::OnTrial);
}

// A-57: the daily check runs in a quiet hour, never during a show, and soon after it's switched on
// A-122: a download that trickles is given up after 10 minutes, across millis() wrapping round
int main() {
  UNITY_BEGIN();
  RUN_TEST(test_urls);
  RUN_TEST(test_config_feed_setting);
  RUN_TEST(test_board_marker);
  RUN_TEST(test_update_trial);
  return UNITY_END();
}
