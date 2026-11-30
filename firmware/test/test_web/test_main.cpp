// What keeps a slow or silent web client from holding the main loop: the live-update handshake
// collected as it arrives, and requests held back until they're complete.
#include <unity.h>

#include <cstring>
#include <string>

#include "aether/web_guard.h"

using namespace aether;
using namespace aether::web_guard;

void setUp() {}
void tearDown() {}

static const char kWsRequest[] =
    "GET / HTTP/1.1\r\nHost: 10.0.20.207:81\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
    "Sec-WebSocket-Key: AAAAAAAAAAAAAAAAAAAAAA==\r\nSec-WebSocket-Version: 13\r\n\r\n";

// A connection that sends nothing, or only part of its request, is never "ready": web.cpp keeps
// asking each loop pass and drops it at kWsHandshakeMs. (It used to wait on it, for 400 s.)
static void test_ws_silent_or_partial_is_not_ready() {
  std::string head, key;
  TEST_ASSERT_TRUE(wsFeed(head, "", 0, key) == Ws::More);
  TEST_ASSERT_TRUE(wsFeed(head, "GET / HTTP/1.1\r\n", 16, key) == Ws::More);
  TEST_ASSERT_TRUE(wsFeed(head, "Sec-WebSocket-Key: AAAAAAAAAAAAAAAAAAAAAA==\r\n", 45, key) == Ws::More);
  TEST_ASSERT_TRUE(key.empty());
}

static void test_ws_whole_request_gives_the_key() {
  std::string head, key;
  TEST_ASSERT_TRUE(wsFeed(head, kWsRequest, strlen(kWsRequest), key) == Ws::Ready);
  TEST_ASSERT_EQUAL_STRING("AAAAAAAAAAAAAAAAAAAAAA==", key.c_str());
}

// The same request a byte at a time (a weak link): ready on the last byte, not before
static void test_ws_byte_at_a_time() {
  std::string head, key;
  const size_t n = strlen(kWsRequest);
  for (size_t i = 0; i + 1 < n; i++) TEST_ASSERT_TRUE(wsFeed(head, kWsRequest + i, 1, key) == Ws::More);
  TEST_ASSERT_TRUE(wsFeed(head, kWsRequest + n - 1, 1, key) == Ws::Ready);
  TEST_ASSERT_EQUAL_STRING("AAAAAAAAAAAAAAAAAAAAAA==", key.c_str());
}

static void test_ws_header_name_any_case_and_bare_newlines() {
  std::string head, key;
  const char *r = "GET / HTTP/1.1\nsec-websocket-KEY:   abcDEF123+/=  \n\n";
  TEST_ASSERT_TRUE(wsFeed(head, r, strlen(r), key) == Ws::Ready);
  TEST_ASSERT_EQUAL_STRING("abcDEF123+/=", key.c_str());
}

static void test_ws_bad_requests() {
  std::string head, key;
  const char *noKey = "GET / HTTP/1.1\r\nHost: x\r\n\r\n";
  TEST_ASSERT_TRUE(wsFeed(head, noKey, strlen(noKey), key) == Ws::Bad);

  head.clear();
  const char *junkKey = "GET / HTTP/1.1\r\nSec-WebSocket-Key: <script>\r\n\r\n";
  TEST_ASSERT_TRUE(wsFeed(head, junkKey, strlen(junkKey), key) == Ws::Bad);

  // Never-ending header: refused once it's past the limit, and it stops growing
  head.clear();
  const std::string filler(300, 'a');
  Ws r = Ws::More;
  for (int i = 0; i < 10 && r == Ws::More; i++) r = wsFeed(head, filler.data(), filler.size(), key);
  TEST_ASSERT_TRUE(r == Ws::Bad);
  TEST_ASSERT_TRUE(head.size() <= kWsMaxHeader + 1);
}

// ---- HTTP requests ---------------------------------------------------------------------------------

static Gate gate(const std::string &seen, size_t available) { return requestGate(seen.data(), seen.size(), available); }

static void test_gate_get_is_parsed_once_its_header_is_in() {
  const std::string get = "GET /api/status HTTP/1.1\r\nHost: node\r\n\r\n";
  TEST_ASSERT_TRUE(gate(get, get.size()) == Gate::Parse);
  TEST_ASSERT_TRUE(gate(get.substr(0, 20), 20) == Gate::WaitHead);  // the rest is still coming
}

// The case that froze shows: the header arrived, the body didn't (the tablet went out of range).
// The server would wait 5 s for it with the lights stopped; now it isn't handed the request.
static void test_gate_waits_for_a_small_body() {
  const std::string head = "POST /api/master HTTP/1.1\r\nContent-Type: application/json\r\nContent-Length: 13\r\n\r\n";
  TEST_ASSERT_TRUE(gate(head, head.size()) == Gate::WaitBody);
  TEST_ASSERT_TRUE(gate(head + "{\"level\"", head.size() + 8) == Gate::WaitBody);
  TEST_ASSERT_TRUE(gate(head + "{\"level\":0.5}", head.size() + 13) == Gate::Parse);
  // Lower-case header name, as some clients send it
  const std::string lower = "POST /api/master HTTP/1.1\r\ncontent-length: 13\r\n\r\n";
  TEST_ASSERT_TRUE(gate(lower, lower.size()) == Gate::WaitBody);
}

static void test_gate_post_with_no_body_is_parsed() {
  const std::string a = "POST /api/cue/go HTTP/1.1\r\nHost: node\r\n\r\n";
  TEST_ASSERT_TRUE(gate(a, a.size()) == Gate::Parse);
  const std::string b = "POST /api/cue/go HTTP/1.1\r\nContent-Length: 0\r\n\r\n";
  TEST_ASSERT_TRUE(gate(b, b.size()) == Gate::Parse);
}

// Bodies that can't sit in the socket's buffer (a firmware upload, a big show) and headers longer
// than the part looked at go to the server as before: waiting here would never end
static void test_gate_big_requests_go_straight_to_the_server() {
  const std::string upload = "POST /api/update HTTP/1.1\r\nContent-Type: multipart/form-data; boundary=x\r\nContent-Length: 1671104\r\n\r\n";
  TEST_ASSERT_TRUE(gate(upload, upload.size()) == Gate::Parse);
  const std::string chunked = "POST /api/show HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n";
  TEST_ASSERT_TRUE(gate(chunked, chunked.size()) == Gate::Parse);
  const std::string longHead = "GET / HTTP/1.1\r\nCookie: " + std::string(kPeek, 'c');
  TEST_ASSERT_TRUE(requestGate(longHead.data(), kPeek, 3000) == Gate::Parse);
  // Just inside the window: waited for. Just outside: not.
  const std::string fits = "POST /api/show HTTP/1.1\r\nContent-Length: 4000\r\n\r\n";
  TEST_ASSERT_TRUE(gate(fits, fits.size()) == Gate::WaitBody);
  const std::string over = "POST /api/show HTTP/1.1\r\nContent-Length: 4090\r\n\r\n";
  TEST_ASSERT_TRUE(gate(over, over.size()) == Gate::Parse);
}

static void test_gate_nonsense_length_is_left_to_the_server() {
  const std::string a = "POST /api/master HTTP/1.1\r\nContent-Length: abc\r\n\r\n";
  TEST_ASSERT_TRUE(gate(a, a.size()) == Gate::Parse);
  const std::string b = "POST /api/master HTTP/1.1\r\nContent-Length: 99999999999999999999\r\n\r\n";
  TEST_ASSERT_TRUE(gate(b, b.size()) == Gate::Parse);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_ws_silent_or_partial_is_not_ready);
  RUN_TEST(test_ws_whole_request_gives_the_key);
  RUN_TEST(test_ws_byte_at_a_time);
  RUN_TEST(test_ws_header_name_any_case_and_bare_newlines);
  RUN_TEST(test_ws_bad_requests);
  RUN_TEST(test_gate_get_is_parsed_once_its_header_is_in);
  RUN_TEST(test_gate_waits_for_a_small_body);
  RUN_TEST(test_gate_post_with_no_body_is_parsed);
  RUN_TEST(test_gate_big_requests_go_straight_to_the_server);
  RUN_TEST(test_gate_nonsense_length_is_left_to_the_server);
  return UNITY_END();
}
