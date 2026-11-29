// Pull updates: versions compare the way releases go, the feed is parsed and checked, bin URLs
// resolve against the feed's, and the feed setting is validated and shared across a cluster.
#include <unity.h>

#include <string>

#include "aether/config.h"
#include "aether/ota_feed.h"

using namespace aether;
using namespace aether::ota_feed;

void setUp() {}
void tearDown() {}

static Version V(const char *s) {
  Version v;
  TEST_ASSERT_TRUE_MESSAGE(parseVersion(s, v), s);
  return v;
}

static const char *kSha = "00112233445566778899aabbccddeeff00112233445566778899AABBCCDDEEFF";

static std::string feedJson(const std::string &boards) {
  return std::string("{\"aethernode\":1,\"version\":\"0.17.0\",\"stage\":\"InDev\",\"date\":\"2026-11-28\",") +
         "\"notes\":[\"Added: pull updates\",\"Fixed: something\"],\"boards\":{" + boards + "}}";
}

static std::string board(const char *name, const char *url = "aethernode-0.17.0.bin", const char *size = "1234567",
                         const char *sha = kSha) {
  return std::string("\"") + name + "\":{\"url\":\"" + url + "\",\"size\":" + size + ",\"sha256\":\"" + sha + "\"}";
}

static void test_parse_version() {
  Version v = V("0.16.0");
  TEST_ASSERT_EQUAL(0, v.major);
  TEST_ASSERT_EQUAL(16, v.minor);
  TEST_ASSERT_EQUAL(0, v.patch);
  TEST_ASSERT_EQUAL_STRING("", v.stage.c_str());
  v = V("v1.2.3 InDev");
  TEST_ASSERT_EQUAL(1, v.major);
  TEST_ASSERT_EQUAL(3, v.patch);
  TEST_ASSERT_EQUAL_STRING("InDev", v.stage.c_str());
  TEST_ASSERT_EQUAL_STRING("Alpha", V("0.11.0-Alpha").stage.c_str());
  TEST_ASSERT_EQUAL_STRING("0.16.0 InDev", toString(V(" 0.16.0 InDev ")).c_str());
  TEST_ASSERT_EQUAL(12, V("0.12.10").minor);
  Version bad;
  for (const char *s : {"", "0.16", "0.16.", "a.b.c", "0.16.0x", "0.16.0 In Dev", "99999.0.0", "0..1", "0.1.2 <b>"})
    TEST_ASSERT_FALSE_MESSAGE(parseVersion(s, bad), s);
}

static void test_compare() {
  TEST_ASSERT_TRUE(compare(V("0.17.0 InDev"), V("0.16.0 InDev")) > 0);
  TEST_ASSERT_TRUE(compare(V("0.16.0 InDev"), V("0.17.0 InDev")) < 0);
  TEST_ASSERT_EQUAL(0, compare(V("0.16.0 InDev"), V("v0.16.0 indev")));
  TEST_ASSERT_TRUE(compare(V("0.10.0"), V("0.9.2")) > 0);  // numbers, not text
  TEST_ASSERT_TRUE(compare(V("1.0.0"), V("0.99.99")) > 0);
  TEST_ASSERT_TRUE(compare(V("0.16.1"), V("0.16.0")) > 0);
  // Same numbers: InDev < Alpha < Beta < a full release (0.11.0 InDev became 0.11.0 Alpha)
  TEST_ASSERT_TRUE(compare(V("0.11.0 Alpha"), V("0.11.0 InDev")) > 0);
  TEST_ASSERT_TRUE(compare(V("0.11.0 Beta"), V("0.11.0 Alpha")) > 0);
  TEST_ASSERT_TRUE(compare(V("0.11.0"), V("0.11.0 Beta")) > 0);
  TEST_ASSERT_EQUAL(0, compare(V("0.11.0 Nightly"), V("0.11.0 InDev")));  // unknown counts as InDev
  // A stage never beats a higher number
  TEST_ASSERT_TRUE(compare(V("0.12.0 InDev"), V("0.11.0")) > 0);
}

static void test_parse_feed() {
  Feed f;
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(parse(feedJson(board("esp32dev") + "," + board("wt32-eth01", "https://x.example/e.bin", "99")), f, err),
                           err.c_str());
  TEST_ASSERT_EQUAL_STRING("0.17.0 InDev", toString(f.version).c_str());
  TEST_ASSERT_EQUAL_STRING("2026-11-28", f.date.c_str());
  TEST_ASSERT_EQUAL(2, f.notes.size());
  TEST_ASSERT_EQUAL_STRING("Added: pull updates", f.notes[0].c_str());
  TEST_ASSERT_EQUAL(2, f.boards.size());
  const Image *a = imageFor(f, "esp32dev");
  TEST_ASSERT_NOT_NULL(a);
  TEST_ASSERT_EQUAL(1234567u, a->size);
  TEST_ASSERT_EQUAL_STRING("aethernode-0.17.0.bin", a->url.c_str());
  TEST_ASSERT_EQUAL_HEX8(0x00, a->sha256[0]);
  TEST_ASSERT_EQUAL_HEX8(0xff, a->sha256[31]);  // upper-case hex is fine
  TEST_ASSERT_EQUAL_STRING(std::string(kSha).substr(0, 32).c_str(), toHex(a->sha256, 16).c_str());
  const Image *b = imageFor(f, "wt32-eth01");
  TEST_ASSERT_NOT_NULL(b);
  TEST_ASSERT_EQUAL(99u, b->size);
  TEST_ASSERT_NULL(imageFor(f, "esp32s3"));

  // notes as one string; no stage: a full release
  TEST_ASSERT_TRUE(parse("{\"aethernode\":1,\"version\":\"1.0.0\",\"notes\":\"Big one\",\"boards\":{" + board("esp32dev") + "}}", f, err));
  TEST_ASSERT_EQUAL_STRING("1.0.0", toString(f.version).c_str());
  TEST_ASSERT_EQUAL(1, f.notes.size());
}

static void test_feed_errors() {
  Feed f;
  f.date = "kept";
  std::string err;
  const struct {
    std::string json;
    const char *why;
  } bad[] = {
      {"not json", "not JSON"},
      {"[1,2]", "an array"},
      {"{\"version\":\"0.17.0\",\"boards\":{" + board("esp32dev") + "}}", "no format marker"},
      {"{\"aethernode\":2,\"version\":\"0.17.0\",\"boards\":{" + board("esp32dev") + "}}", "a newer format"},
      {"{\"aethernode\":1,\"version\":\"seventeen\",\"boards\":{" + board("esp32dev") + "}}", "a bad version"},
      {feedJson(""), "no boards"},
      {feedJson(board("esp32dev", "")), "no url"},
      {feedJson(board("esp32dev", "a.bin", "0")), "size 0"},
      {feedJson(board("esp32dev", "a.bin", "-5")), "negative size"},
      {feedJson(board("esp32dev", "a.bin", "\"12\"")), "size as text"},
      {feedJson(board("esp32dev", "a.bin", "99999999")), "too big"},
      {feedJson(board("esp32dev", "a.bin", "10", "abc")), "short sha256"},
      {feedJson(board("esp32dev", "a.bin", "10", "zz112233445566778899aabbccddeeff00112233445566778899aabbccddeeff")),
       "sha256 not hex"},
      {feedJson(board("esp32dev") + "," + "\"wt32-eth01\":{\"url\":\"b.bin\"}"), "one good board, one bad"},
      {std::string(kMaxFeedBytes + 1, ' '), "too long"},
  };
  for (const auto &b : bad) {
    err.clear();
    TEST_ASSERT_FALSE_MESSAGE(parse(b.json, f, err), b.why);
    TEST_ASSERT_FALSE_MESSAGE(err.empty(), b.why);
  }
  TEST_ASSERT_EQUAL_STRING("kept", f.date.c_str());  // a failed parse leaves the feed alone
}

static void test_too_many_notes_are_cut() {
  std::string notes;
  for (int i = 0; i < 100; i++) notes += std::string(i ? "," : "") + "\"n" + std::to_string(i) + "\"";
  Feed f;
  std::string err;
  TEST_ASSERT_TRUE(parse("{\"aethernode\":1,\"version\":\"0.17.0\",\"notes\":[" + notes + "],\"boards\":{" +
                             board("esp32dev") + "}}",
                         f, err));
  TEST_ASSERT_EQUAL(kMaxNotes, f.notes.size());
}

static void test_urls() {
  TEST_ASSERT_TRUE(validUrl("https://github.com/a/b/releases/latest/download/latest.json"));
  TEST_ASSERT_TRUE(validUrl("https://nas.example:8443/aethernode/latest.json"));
  TEST_ASSERT_FALSE(validUrl("http://nas.local/latest.json"));  // https only
  TEST_ASSERT_FALSE(validUrl("https://"));
  TEST_ASSERT_FALSE(validUrl("https:///x"));
  TEST_ASSERT_FALSE(validUrl("https://a b/x"));
  TEST_ASSERT_FALSE(validUrl("ftp://x/y"));
  TEST_ASSERT_FALSE(validUrl(""));

  const std::string feed = "https://h.example/fw/latest.json?x=1";
  TEST_ASSERT_EQUAL_STRING("https://h.example/fw/a.bin", resolveUrl(feed, "a.bin").c_str());
  TEST_ASSERT_EQUAL_STRING("https://h.example/other/a.bin", resolveUrl(feed, "/other/a.bin").c_str());
  TEST_ASSERT_EQUAL_STRING("https://cdn.example/a.bin", resolveUrl(feed, "https://cdn.example/a.bin").c_str());
  TEST_ASSERT_EQUAL_STRING("https://h.example/a.bin", resolveUrl("https://h.example", "a.bin").c_str());
  TEST_ASSERT_EQUAL_STRING("https://h.example/a.bin", resolveUrl("https://h.example/", "a.bin").c_str());
  TEST_ASSERT_EQUAL_STRING(
      "https://github.com/o/r/releases/download/v0.17.0/x.bin",
      resolveUrl("https://github.com/o/r/releases/download/v0.17.0/latest.json", "x.bin").c_str());
  TEST_ASSERT_EQUAL_STRING("", resolveUrl(feed, "http://h.example/a.bin").c_str());  // no downgrade
  TEST_ASSERT_EQUAL_STRING("", resolveUrl("http://h.example/latest.json", "a.bin").c_str());
  TEST_ASSERT_EQUAL_STRING("", resolveUrl(feed, "").c_str());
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

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_parse_version);
  RUN_TEST(test_compare);
  RUN_TEST(test_parse_feed);
  RUN_TEST(test_feed_errors);
  RUN_TEST(test_too_many_notes_are_cut);
  RUN_TEST(test_urls);
  RUN_TEST(test_config_feed_setting);
  return UNITY_END();
}
