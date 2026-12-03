// Nodes bringing each other up to date (aether/fw_share.h, 0.32.0): versions are compared by their
// numbers, a node takes only newer firmware for its own board, the plan skips what it must (and
// says why) and puts a cluster's leader last, a node fetches only from a private address, the
// ticket runs out, and the other node's answer is read right.
#include <unity.h>

#include <string>
#include <vector>

#include "aether/fw_share.h"

using namespace aether::fw_share;

void setUp() {}
void tearDown() {}

static void test_versions() {
  Version v = parseVersion("0.31.0 Alpha");
  TEST_ASSERT_TRUE(v.ok);
  TEST_ASSERT_EQUAL(0, v.major);
  TEST_ASSERT_EQUAL(31, v.minor);
  TEST_ASSERT_EQUAL(0, v.patch);
  TEST_ASSERT_TRUE(parseVersion("1.2.3").ok);
  TEST_ASSERT_TRUE(parseVersion("v0.30.2 InDev").ok);
  TEST_ASSERT_FALSE(parseVersion("0.31 Alpha").ok);
  TEST_ASSERT_FALSE(parseVersion("").ok);
  TEST_ASSERT_FALSE(parseVersion("x.1.2").ok);
  TEST_ASSERT_FALSE(parseVersion("0.31.0beta").ok);

  // by number, not as text: 0.9 is older than 0.10, and the stage doesn't count
  TEST_ASSERT_TRUE(compare("0.9.0 Alpha", "0.10.0 Alpha") < 0);
  TEST_ASSERT_TRUE(compare("0.30.2 Alpha", "0.31.0 Alpha") < 0);
  TEST_ASSERT_TRUE(compare("0.31.1 Alpha", "0.31.0 Alpha") > 0);
  TEST_ASSERT_TRUE(compare("1.0.0 Alpha", "0.99.99 Alpha") > 0);
  TEST_ASSERT_EQUAL(0, compare("0.31.0 Alpha", "0.31.0 InDev"));
  // one that can't be read is older than any that can
  TEST_ASSERT_TRUE(compare("", "0.0.1 InDev") < 0);
  TEST_ASSERT_TRUE(compare("0.0.1 InDev", "garbage") > 0);
  TEST_ASSERT_EQUAL(0, compare("", "garbage"));
}

static void test_refuse() {
  TEST_ASSERT_EQUAL_STRING("", refuse("0.30.2 Alpha", "esp32dev", "0.31.0 Alpha", "esp32dev").c_str());
  // never across boards (an esp32dev image takes a WT32-ETH01 off its network), in either direction
  TEST_ASSERT_TRUE(refuse("0.30.2 Alpha", "wt32-eth01", "0.31.0 Alpha", "esp32dev").find("for the esp32dev board") != std::string::npos);
  TEST_ASSERT_FALSE(refuse("0.30.2 Alpha", "esp32dev", "0.31.0 Alpha", "wt32-eth01").empty());
  TEST_ASSERT_FALSE(refuse("0.30.2 Alpha", "esp32dev", "0.31.0 Alpha", "").empty());
  // only newer
  TEST_ASSERT_FALSE(refuse("0.31.0 Alpha", "esp32dev", "0.31.0 Alpha", "esp32dev").empty());
  TEST_ASSERT_TRUE(refuse("0.32.0 Alpha", "esp32dev", "0.31.0 Alpha", "esp32dev").find("0.32.0 Alpha already") != std::string::npos);
  TEST_ASSERT_FALSE(refuse("0.30.2 Alpha", "esp32dev", "new", "esp32dev").empty());
}

static Node node(const char *name, const char *ip, const char *fw, const char *board = "esp32dev") {
  Node n;
  n.name = name, n.ip = ip, n.fw = fw, n.board = board;
  return n;
}

static void test_plan() {
  std::vector<Node> nodes = {
      node("stage-left", "10.0.20.11", "0.30.2 Alpha"),
      node("foh", "10.0.20.12", "0.29.0 Alpha"),
      node("wired", "10.0.20.13", "0.30.0 Alpha", "wt32-eth01"),
      node("same", "10.0.20.14", "0.31.0 Alpha"),
      node("newer", "10.0.20.15", "0.32.0 Alpha"),
      node("odd", "10.0.20.16", "custom"),
      node("away", "", "0.30.0 Alpha"),
      node("checking", "10.0.20.17", "0.30.0 Alpha"),
      node("twice", "10.0.20.18", "0.30.0 Alpha"),
      node("boss", "10.0.20.19", "0.30.0 Alpha"),
      node("annex", "10.0.20.20", "0.30.0 Alpha"),
  };
  nodes[7].trial = true;
  nodes[8].clash = true;
  nodes[9].leader = true;
  const Plan p = plan("0.31.0 Alpha", "esp32dev", nodes);
  // the older nodes for this board, by name, the leader last
  TEST_ASSERT_EQUAL(4, p.steps.size());
  TEST_ASSERT_EQUAL_STRING("annex", p.steps[0].name.c_str());
  TEST_ASSERT_EQUAL_STRING("foh", p.steps[1].name.c_str());
  TEST_ASSERT_EQUAL_STRING("stage-left", p.steps[2].name.c_str());
  TEST_ASSERT_EQUAL_STRING("boss", p.steps[3].name.c_str());
  // the rest, each with its reason
  TEST_ASSERT_EQUAL(7, p.skipped.size());
  auto why = [&](const char *name) {
    for (const Skip &s : p.skipped)
      if (s.name == name) return s.why;
    return std::string("(not skipped)");
  };
  TEST_ASSERT_EQUAL_STRING("built for the wt32-eth01 board", why("wired").c_str());
  TEST_ASSERT_EQUAL_STRING("up to date", why("same").c_str());
  TEST_ASSERT_EQUAL_STRING("newer (0.32.0 Alpha)", why("newer").c_str());
  TEST_ASSERT_EQUAL_STRING("its version can't be read", why("odd").c_str());
  TEST_ASSERT_EQUAL_STRING("no address on this network", why("away").c_str());
  TEST_ASSERT_TRUE(why("checking").find("still checking its last update") == 0);
  TEST_ASSERT_EQUAL_STRING("two devices answer as it", why("twice").c_str());

  // a wired node plans for wired nodes only
  const Plan w = plan("0.31.0 Alpha", "wt32-eth01", nodes);
  TEST_ASSERT_EQUAL(1, w.steps.size());
  TEST_ASSERT_EQUAL_STRING("wired", w.steps[0].name.c_str());
  // nothing to do
  TEST_ASSERT_EQUAL(0, plan("0.31.0 Alpha", "esp32dev", {}).steps.size());
}

static void test_private_ipv4() {
  for (const char *ok : {"10.0.20.165", "172.16.0.1", "172.31.255.254", "192.168.1.57", "169.254.3.4"})
    TEST_ASSERT_TRUE_MESSAGE(privateIpv4(ok), ok);
  for (const char *bad : {"", "8.8.8.8", "172.32.0.1", "192.169.0.1", "10.0.0", "10.0.0.1.2", "10.0.0.256", "10.0.0.01",
                          "10.0.0.1:80", "aethernode.local", " 10.0.0.1", "10.0.0.1/x", "1000.0.0.1"})
    TEST_ASSERT_FALSE_MESSAGE(privateIpv4(bad), bad);
}

static void test_ticket() {
  Ticket t;
  TEST_ASSERT_FALSE(t.check("", 0));  // none given yet
  const uint8_t r[16] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0xfe, 0xff};
  const std::string v = t.issue(r, 1000);
  TEST_ASSERT_EQUAL_STRING("000102030405060708090a0b0c0dfeff", v.c_str());
  TEST_ASSERT_TRUE(t.check(v, 1000));
  TEST_ASSERT_TRUE(t.check(v, 1000 + Ticket::kTicketMs - 1));
  TEST_ASSERT_FALSE(t.check(v, 1000 + Ticket::kTicketMs));  // run out
  TEST_ASSERT_FALSE(t.check("000102030405060708090a0b0c0dfefe", 2000));
  TEST_ASSERT_FALSE(t.check(v.substr(0, 31), 2000));
  TEST_ASSERT_FALSE(t.check("", 2000));
  // across the clock wrapping round
  const std::string w = t.issue(r, 0xFFFFFF00u);
  TEST_ASSERT_TRUE(t.check(w, 0x100));
  t.clear();
  TEST_ASSERT_FALSE(t.check(w, 0x100));
}

static void test_head() {
  Head h;
  TEST_ASSERT_TRUE(parseHead("HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\ncontent-length: 1592288\r\n"
                             "X-AetherNode-Version: 0.31.0 Alpha\r\nX-AetherNode-Board: esp32dev\r\n"
                             "X-AetherNode-MD5: 0123456789ABCDEF0123456789abcdef\r\n\r\n",
                             h));
  TEST_ASSERT_EQUAL(200, h.status);
  TEST_ASSERT_EQUAL(1592288, h.length);
  TEST_ASSERT_EQUAL_STRING("0.31.0 Alpha", h.fw.c_str());
  TEST_ASSERT_EQUAL_STRING("esp32dev", h.board.c_str());
  TEST_ASSERT_EQUAL_STRING("0123456789abcdef0123456789abcdef", h.md5.c_str());

  TEST_ASSERT_TRUE(parseHead("HTTP/1.1 401 Unauthorized\r\nWWW-Authenticate: Basic realm=\"AetherNode\"\r\n\r\n", h));
  TEST_ASSERT_EQUAL(401, h.status);
  TEST_ASSERT_EQUAL(-1, h.length);
  TEST_ASSERT_TRUE(h.fw.empty() && h.board.empty());
  // a checksum that isn't 32 hex characters isn't used; nor a length that isn't a number
  TEST_ASSERT_TRUE(parseHead("HTTP/1.0 200 OK\nContent-Length: 12x\nX-AetherNode-MD5: nope\n\n", h));
  TEST_ASSERT_EQUAL(-1, h.length);
  TEST_ASSERT_TRUE(h.md5.empty());
  // and what isn't an HTTP answer
  TEST_ASSERT_FALSE(parseHead("", h));
  TEST_ASSERT_FALSE(parseHead("SSH-2.0-OpenSSH\r\n\r\n", h));
  TEST_ASSERT_FALSE(parseHead("HTTP/1.1 abc\r\n\r\n", h));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_versions);
  RUN_TEST(test_refuse);
  RUN_TEST(test_plan);
  RUN_TEST(test_private_ipv4);
  RUN_TEST(test_ticket);
  RUN_TEST(test_head);
  return UNITY_END();
}
