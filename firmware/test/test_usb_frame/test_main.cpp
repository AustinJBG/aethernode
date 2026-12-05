// The frame lines that carry the node's page over the USB cable (aether/usb_frame.h). The laptop
// side (scripts/usb-page.py) makes and reads the same lines; the vectors here are checked there too.
#include <unity.h>

#include <string>

#include "aether/usb_frame.h"

using namespace aether;
using namespace aether::usb_frame;

void setUp() {}
void tearDown() {}

static std::string body(const std::string &line) {
  // a made line is "\n" mark ... "\n": the text parse() takes is between the mark and the end
  TEST_ASSERT_TRUE(line.size() > 3);
  TEST_ASSERT_EQUAL_CHAR('\n', line[0]);
  TEST_ASSERT_EQUAL_CHAR(kMark, line[1]);
  TEST_ASSERT_EQUAL_CHAR('\n', line.back());
  return line.substr(2, line.size() - 3);
}

static void test_base64_both_ways() {
  const std::string cases[] = {"", "f", "fo", "foo", "foob", "fooba", "foobar", std::string("\0\xff\x10", 3)};
  const char *const want[] = {"", "Zg==", "Zm8=", "Zm9v", "Zm9vYg==", "Zm9vYmE=", "Zm9vYmFy", "AP8Q"};
  for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
    const std::string &s = cases[i];
    const std::string b = base64(reinterpret_cast<const uint8_t *>(s.data()), s.size());
    TEST_ASSERT_EQUAL_STRING(want[i], b.c_str());
    std::string back;
    TEST_ASSERT_TRUE(unbase64(b, back));
    TEST_ASSERT_TRUE(back == s);
  }
  std::string x;
  TEST_ASSERT_FALSE(unbase64("Zm9", x));      // not a multiple of 4
  TEST_ASSERT_FALSE(unbase64("Zm=v", x));     // padding in the middle
  TEST_ASSERT_FALSE(unbase64("Z===", x));     // too much padding
  TEST_ASSERT_FALSE(unbase64("Zm9v Zm9v", x));  // not base64
}

static void test_crc_is_ccitt_false() {
  const uint8_t check[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
  TEST_ASSERT_EQUAL_HEX16(0x29B1, crc16(check, sizeof(check)));
}

static void test_made_frames_read_back() {
  const std::string req = "GET /api/status HTTP/1.1\r\nHost: localhost:8080\r\n\r\n";
  Frame f;
  TEST_ASSERT_TRUE(parse(body(make('D', 7, req)), f));
  TEST_ASSERT_EQUAL_CHAR('D', f.kind);
  TEST_ASSERT_EQUAL_UINT8(7, f.channel);
  TEST_ASSERT_TRUE(f.data == req);

  TEST_ASSERT_TRUE(parse(body(make('c', 255)), f));
  TEST_ASSERT_EQUAL_CHAR('c', f.kind);
  TEST_ASSERT_EQUAL_UINT8(255, f.channel);
  TEST_ASSERT_TRUE(f.data.empty());

  // the same line the laptop makes (scripts/usb-page.py's own check uses it too)
  TEST_ASSERT_EQUAL_STRING("\n\x1eO3 ODA= dd8d\n", make('O', 3, std::string("80")).c_str());
}

static void test_spoiled_frames_are_refused() {
  const std::string good = body(make('d', 1, std::string("HTTP/1.1 200 OK\r\n")));
  Frame f;
  TEST_ASSERT_TRUE(parse(good, f));
  // a log line landed in the middle of it
  std::string cut = good;
  cut.insert(10, "NET sta up");
  TEST_ASSERT_FALSE(parse(cut, f));
  // a byte changed on the way
  for (size_t i = 0; i < good.size(); i++) {
    std::string bad = good;
    bad[i] = bad[i] == 'A' ? 'B' : 'A';
    TEST_ASSERT_FALSE(parse(bad, f));
  }
  TEST_ASSERT_FALSE(parse("", f));
  TEST_ASSERT_FALSE(parse("d1  0000", f));        // wrong CRC for nothing
  TEST_ASSERT_FALSE(parse("d256  1234", f));      // channel too big
  TEST_ASSERT_FALSE(parse("1d  ffff", f));        // no kind
  // more data than a frame carries
  const std::string big(kMaxData + 1, 'x');
  TEST_ASSERT_FALSE(parse(body(make('D', 1, big)), f));
  const std::string most(kMaxData, 'x');
  TEST_ASSERT_TRUE(parse(body(make('D', 1, most)), f));
  TEST_ASSERT_TRUE(make('D', 1, most).size() <= kMaxLine);
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_base64_both_ways);
  RUN_TEST(test_crc_is_ccitt_false);
  RUN_TEST(test_made_frames_read_back);
  RUN_TEST(test_spoiled_frames_are_refused);
  return UNITY_END();
}
