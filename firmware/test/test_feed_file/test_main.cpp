// The update feed as scripts/ota_feed.py writes it, read by the node's own parser (T-05). The other
// feed tests (test_ota) parse strings written inside the test, so a format drift between the
// writer and the reader (a renamed key, a size written as text) would pass every test and ship a
// feed every node refuses.
//
// CI's firmware job writes the feed from its build and runs this with AETHER_FEED_DIR set to the
// folder that holds latest.json and the bins. Without it (the ordinary test run) it is skipped.
#include <unity.h>

#include <cstdio>
#include <cstdlib>
#include <string>

#include "aether/ota_feed.h"
#include "aether/version.h"

using namespace aether;
using namespace aether::ota_feed;

void setUp() {}
void tearDown() {}

static bool readFile(const std::string &path, std::string &out) {
  FILE *f = fopen(path.c_str(), "rb");
  if (!f) return false;
  char buf[4096];
  size_t n;
  out.clear();
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
  fclose(f);
  return true;
}

static long fileSize(const std::string &path) {
  FILE *f = fopen(path.c_str(), "rb");
  if (!f) return -1;
  fseek(f, 0, SEEK_END);
  const long n = ftell(f);
  fclose(f);
  return n;
}

void test_the_written_feed_reads_back() {
  const char *dir = getenv("AETHER_FEED_DIR");
  if (!dir || !*dir) TEST_IGNORE_MESSAGE("AETHER_FEED_DIR not set: CI's firmware job runs this on the feed it writes");
  std::string json, err;
  TEST_ASSERT_TRUE_MESSAGE(readFile(std::string(dir) + "/latest.json", json), "no latest.json in AETHER_FEED_DIR");
  Feed f;
  TEST_ASSERT_TRUE_MESSAGE(parse(json, f, err), err.c_str());
  // the version a node would compare against its own
  Version mine;
  TEST_ASSERT_TRUE(parseVersion(AETHER_FW_LABEL, mine));
  TEST_ASSERT_EQUAL_STRING(toString(mine).c_str(), toString(f.version).c_str());
  // both boards, each the size of its file
  for (const char *board : {"esp32dev", "wt32-eth01"}) {
    const Image *img = imageFor(f, board);
    TEST_ASSERT_NOT_NULL_MESSAGE(img, board);
    TEST_ASSERT_EQUAL_INT_MESSAGE(static_cast<long>(img->size), fileSize(std::string(dir) + "/" + img->url), board);
  }
  TEST_ASSERT_TRUE(f.notes.size() >= 1 && f.notes.size() <= kMaxNotes);
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_the_written_feed_reads_back);
  return UNITY_END();
}
