// Who may do what over the web API, which pages may ask, what text from the network is kept, and
// which nodes may be adopted.
#include <unity.h>

#include <set>
#include <string>

#include "aether/access.h"
#include "aether/config.h"

using namespace aether;
using namespace aether::access;

void setUp() {}
void tearDown() {}

static Who who(bool passwordSet, bool adminOk, bool tokenOk, bool ownAp) {
  Who w;
  w.passwordSet = passwordSet, w.adminOk = adminOk, w.tokenOk = tokenOk, w.ownAp = ownAp;
  return w;
}

// A new node has no password: everything works, from any network, so its first password can be
// set from wherever its owner is (0.31.0; before, firmware, backups, the cluster and the first
// password were taken only over its own access point). The page says so until one is set.
static void test_no_password() {
  const Who lan = who(false, false, false, false), ap = who(false, false, false, true);
  for (Level l : {Level::Control, Level::Admin, Level::Risky}) {
    TEST_ASSERT_TRUE(decide(l, lan) == Verdict::Allow);
    TEST_ASSERT_TRUE(decide(l, ap) == Verdict::Allow);
  }
  Who locked = lan;
  locked.lockControl = true;  // (no lock without a password to open it)
  TEST_ASSERT_TRUE(decide(Level::Control, locked) == Verdict::Allow);
}

// With a password: running the show stays open, and settings, firmware and the rest need the admin
// login (touching a light used to ask for it). The API token runs the show and nothing else.
static void test_with_password() {
  const Who nobody = who(true, false, false, false), token = who(true, false, true, false), admin = who(true, true, false, false);
  TEST_ASSERT_TRUE(decide(Level::Control, nobody) == Verdict::Allow);
  for (Level l : {Level::Admin, Level::Risky}) TEST_ASSERT_TRUE(decide(l, nobody) == Verdict::Login);
  for (Level l : {Level::Control, Level::Admin, Level::Risky}) TEST_ASSERT_TRUE(decide(l, admin) == Verdict::Allow);
  TEST_ASSERT_TRUE(decide(Level::Control, token) == Verdict::Allow);
  TEST_ASSERT_TRUE(decide(Level::Admin, token) == Verdict::Login);
  TEST_ASSERT_TRUE(decide(Level::Risky, token) == Verdict::Login);
  // being on the access point is no login once a password exists
  TEST_ASSERT_TRUE(decide(Level::Risky, who(true, false, false, true)) == Verdict::Login);
  TEST_ASSERT_TRUE(decide(Level::Admin, who(true, false, true, true)) == Verdict::Login);
}

// The page locked (Setup > Security): running the show needs the login or the API token too
static void test_locked_page() {
  Who nobody = who(true, false, false, false), token = who(true, false, true, false), admin = who(true, true, false, false);
  nobody.lockControl = token.lockControl = admin.lockControl = true;
  for (Level l : {Level::Control, Level::Admin, Level::Risky}) {
    TEST_ASSERT_TRUE(decide(l, nobody) == Verdict::Login);
    TEST_ASSERT_TRUE(decide(l, admin) == Verdict::Allow);
  }
  TEST_ASSERT_TRUE(decide(Level::Control, token) == Verdict::Allow);  // (Companion keeps working)
  TEST_ASSERT_TRUE(decide(Level::Admin, token) == Verdict::Login);
}

static void test_private_origin() {
  TEST_ASSERT_TRUE(privateOrigin("http://10.0.20.207"));
  TEST_ASSERT_TRUE(privateOrigin("http://192.168.4.1:80"));
  TEST_ASSERT_TRUE(privateOrigin("http://172.16.0.9"));
  TEST_ASSERT_TRUE(privateOrigin("http://172.31.255.254"));
  TEST_ASSERT_TRUE(privateOrigin("http://aethernode-aa34.local"));
  TEST_ASSERT_TRUE(privateOrigin("http://Booth.LOCAL:80"));
  // names that only start like a private address (these used to pass)
  TEST_ASSERT_FALSE(privateOrigin("http://10.evil.example"));
  TEST_ASSERT_FALSE(privateOrigin("http://192.168.evil.example"));
  TEST_ASSERT_FALSE(privateOrigin("http://172.20.evil.example"));
  TEST_ASSERT_FALSE(privateOrigin("http://10.0.0.1.evil.example"));
  TEST_ASSERT_FALSE(privateOrigin("http://172.32.0.1"));
  TEST_ASSERT_FALSE(privateOrigin("http://8.8.8.8"));
  TEST_ASSERT_FALSE(privateOrigin("http://10.0.0.256"));
  TEST_ASSERT_FALSE(privateOrigin("https://10.0.20.207"));
  TEST_ASSERT_FALSE(privateOrigin("http://evil.example"));
  TEST_ASSERT_FALSE(privateOrigin("http://.local"));
  TEST_ASSERT_FALSE(privateOrigin("http://a b.local"));
  TEST_ASSERT_FALSE(privateOrigin("null"));
  TEST_ASSERT_FALSE(privateOrigin(""));
}

// A page on another site open in the operator's browser can make it send requests to a node,
// login and all. They carry that page's Origin, and are refused.
static void test_origin_allowed() {
  const How none, json = [] { How h; h.json = true; return h; }(), mark = [] { How h; h.mark = true; return h; }(),
            reads = [] { How h; h.reads = true; return h; }();
  // no Origin: not a browser page (Companion, curl)
  TEST_ASSERT_TRUE(originAllowed("", "10.0.20.207", false, none));
  // the node's own page, however it was reached
  TEST_ASSERT_TRUE(originAllowed("http://10.0.20.207", "10.0.20.207", false, none));
  TEST_ASSERT_TRUE(originAllowed("http://aethernode-aa34.local", "AetherNode-AA34.local", false, none));
  TEST_ASSERT_TRUE(originAllowed("http://192.168.4.1", "192.168.4.1:80", false, none));
  TEST_ASSERT_TRUE(originAllowed("http://aethernode-aa34", "aethernode-aa34", false, none));        // the router's name for it
  TEST_ASSERT_TRUE(originAllowed("http://aethernode-aa34.lan", "aethernode-aa34.lan", false, none));
  TEST_ASSERT_TRUE(originAllowed("http://8.8.8.8", "8.8.8.8", false, none));                        // any address, typed as one
  // another site's page
  TEST_ASSERT_FALSE(originAllowed("https://evil.example", "10.0.20.207", false, json));
  TEST_ASSERT_FALSE(originAllowed("https://evil.example", "10.0.20.207", true, json));
  TEST_ASSERT_FALSE(originAllowed("null", "10.0.20.207", true, json));
  TEST_ASSERT_FALSE(originAllowed("http://10.evil.example", "10.0.20.207", true, json));
  // a site on the internet that pointed its own name at the node after its page loaded: Origin
  // and Host match, and it is still not the node's own page
  TEST_ASSERT_FALSE(originAllowed("http://evil.example", "evil.example", false, json));
  TEST_ASSERT_FALSE(originAllowed("http://evil.example", "evil.example", true, json));
  TEST_ASSERT_FALSE(originAllowed("http://aethernode-aa34.evil.example", "aethernode-aa34.evil.example", false, json));
  TEST_ASSERT_FALSE(originAllowed("http://local.evil.example:80", "local.evil.example:80", false, none));
  // another node's page: only on the routes made for it
  TEST_ASSERT_FALSE(originAllowed("http://10.0.20.165", "10.0.20.207", false, json));
  TEST_ASSERT_TRUE(originAllowed("http://10.0.20.165", "10.0.20.207", true, json));
  TEST_ASSERT_TRUE(originAllowed("http://aethernode-c23c.local", "10.0.20.207", true, json));
  // and only sent as such a page sends it. A form on a page at a private address (anyone's laptop
  // on the venue network) goes out with the operator's stored login: it can't be JSON and can't
  // carry a header of its own, so that is what a change from another node's page must have.
  TEST_ASSERT_FALSE(originAllowed("http://192.168.1.66", "10.0.20.207", true, none));
  TEST_ASSERT_FALSE(originAllowed("http://anything.local", "10.0.20.207", true, none));
  TEST_ASSERT_TRUE(originAllowed("http://10.0.20.165", "10.0.20.207", true, mark));   // the firmware upload
  TEST_ASSERT_TRUE(originAllowed("http://10.0.20.165", "10.0.20.207", true, reads));  // reading changes nothing
}

static void test_local_host() {
  TEST_ASSERT_TRUE(localHost("10.0.20.207"));
  TEST_ASSERT_TRUE(localHost("192.168.4.1:80"));
  TEST_ASSERT_TRUE(localHost("aethernode-aa34.local"));
  TEST_ASSERT_TRUE(localHost("AETHERNODE-AA34.LOCAL"));
  TEST_ASSERT_TRUE(localHost("booth"));
  TEST_ASSERT_TRUE(localHost("booth.home.arpa"));
  TEST_ASSERT_TRUE(localHost("booth.internal"));
  TEST_ASSERT_FALSE(localHost(""));
  TEST_ASSERT_FALSE(localHost("evil.example"));
  TEST_ASSERT_FALSE(localHost("booth.local.evil.example"));
  TEST_ASSERT_FALSE(localHost("10.0.20.207.evil.example"));
  TEST_ASSERT_FALSE(localHost("a b"));
  TEST_ASSERT_FALSE(localHost(".local"));
}

static void test_text_from_the_network() {
  TEST_ASSERT_EQUAL_STRING("aethernode-6e7c", hostText("aethernode-6e7c").c_str());
  TEST_ASSERT_EQUAL_STRING("booth-left", hostText("Booth-Left").c_str());
  TEST_ASSERT_EQUAL_STRING("xalert1", hostText("x');alert(1);//").c_str());
  TEST_ASSERT_EQUAL_STRING("", hostText("<>\"'").c_str());
  TEST_ASSERT_EQUAL(32, static_cast<int>(hostText(std::string(80, 'a')).size()));
  TEST_ASSERT_EQUAL_STRING("0.19.15 InDev", plainText("0.19.15 InDev").c_str());
  TEST_ASSERT_EQUAL_STRING("stuck (watchdog)", plainText("stuck (watchdog)").c_str());
  TEST_ASSERT_EQUAL_STRING("ab", plainText("a<>\"'&`\\b").c_str());
  TEST_ASSERT_EQUAL_STRING("ab", plainText(std::string("a\n\t\x01") + "b").c_str());
  TEST_ASSERT_EQUAL(24, static_cast<int>(plainText(std::string(80, 'z'), 24).size()));
}


// 0.30.1: every node starts with the same access-point password, so the first one is easy to join
static void test_default_ap_password() {
  NodeConfig c;
  TEST_ASSERT_EQUAL_STRING(kDefaultApPass, c.apPass.c_str());
  TEST_ASSERT_EQUAL_STRING("aethernode", kDefaultApPass);
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(validateConfig(c, err), err.c_str());
}

// Adoption gives a node a network and a cluster with no login, so only a node nobody has set up
// may be adopted. (Any node running on its own access point used to be, lights, show and all.)
static void test_adoptable() {
  NodeConfig fresh;
  TEST_ASSERT_TRUE(adoptable(fresh, false, false));
  TEST_ASSERT_FALSE(adoptable(fresh, false, true));  // on a network already
  TEST_ASSERT_FALSE(adoptable(fresh, true, false));  // it has looks or cues of its own
  NodeConfig c = fresh;
  c.adminPass = "somebody-set-this";
  TEST_ASSERT_FALSE(adoptable(c, false, false));
  c = fresh;
  c.wifiSsid = "venue";
  TEST_ASSERT_FALSE(adoptable(c, false, false));
  c = fresh;
  c.clusterName = "main";
  TEST_ASSERT_FALSE(adoptable(c, false, false));
  c = fresh;
  addLight(c, 3);  // lights alone don't claim it: a board flashed with its lights built in is still new
  TEST_ASSERT_TRUE(adoptable(c, false, false));
}

// On a node with no admin password, anyone on the network could set the first one through the
// settings request, and so own the node: its firmware, its keys, its cluster. The settings that
// hand a node over are named here, and web.cpp only takes them from the network once a password
// is set.
static void test_settings_that_hand_the_node_over() {
  NodeConfig a;
  NodeConfig b = a;
  TEST_ASSERT_FALSE(handsOverNode(a, b));
  b.name = "booth";
  b.universe = 3;
  b.wifiSsid = "venue";
  b.tz = "PST8PDT";
  b.sendMs = 80;
  TEST_ASSERT_FALSE(handsOverNode(a, b));  // setting a node up is still open
  b = a, b.adminPass = "x";
  TEST_ASSERT_TRUE(handsOverNode(a, b));
  b = a, b.apiToken = "t";
  TEST_ASSERT_TRUE(handsOverNode(a, b));
  b = a, b.apPass = "another-one";
  TEST_ASSERT_TRUE(handsOverNode(a, b));
  b = a, b.clusterName = "theirs";
  TEST_ASSERT_TRUE(handsOverNode(a, b));
  b = a, b.clusterKey[15] = 1;
  TEST_ASSERT_TRUE(handsOverNode(a, b));
  b = a, b.clusterChannel = static_cast<uint8_t>(a.clusterChannel + 1);
  TEST_ASSERT_TRUE(handsOverNode(a, b));
  b = a, b.otaFeed = "https://elsewhere.example/latest.json";
  TEST_ASSERT_TRUE(handsOverNode(a, b));
  // and what that means for a request: with no password, allowed (0.31.0: so the first password
  // can be set from the node's network); with one, the admin login
  access::Who lan;
  TEST_ASSERT_TRUE(access::decide(access::Level::Risky, lan) == access::Verdict::Allow);
  access::Who guest;
  guest.passwordSet = true;
  TEST_ASSERT_TRUE(access::decide(access::Level::Risky, guest) == access::Verdict::Login);
  access::Who admin;
  admin.passwordSet = admin.adminOk = true;
  TEST_ASSERT_TRUE(access::decide(access::Level::Risky, admin) == access::Verdict::Allow);
}

// A-119: five wrong logins from one address hold it off for 30 s; others carry on
static void test_login_guard() {
  LoginGuard g;
  const uint32_t a = 0x0A001405, b = 0x0A001406;
  for (uint32_t t0 : {1000u, 0xFFFFF000u}) {  // also with millis() about to wrap
    LoginGuard h;
    uint32_t t = t0;
    for (int i = 0; i < 4; i++, t += 500) {
      TEST_ASSERT_FALSE(h.held(a, t));
      h.failed(a, t);
    }
    TEST_ASSERT_FALSE(h.held(a, t));
    h.failed(a, t);  // the fifth
    TEST_ASSERT_TRUE(h.held(a, t));
    TEST_ASSERT_TRUE(h.held(a, t + LoginGuard::kHoldMs - 1));
    TEST_ASSERT_FALSE(h.held(b, t));  // another address isn't
    TEST_ASSERT_FALSE(h.held(a, t + LoginGuard::kHoldMs));  // and after 30 s: free again
    h.failed(a, t + LoginGuard::kHoldMs);
    TEST_ASSERT_FALSE(h.held(a, t + LoginGuard::kHoldMs));  // counting from one
  }
  // slow guesses add up: each within 30 s of the last
  uint32_t t = 1000;
  for (int i = 0; i < 5; i++, t += 25000) g.failed(a, t);
  TEST_ASSERT_TRUE(g.held(a, t - 25000));
  // a login that works clears the count
  LoginGuard p;
  for (int i = 0; i < 4; i++) p.failed(b, 1000);
  p.passed(b);
  p.failed(b, 1000);
  TEST_ASSERT_FALSE(p.held(b, 1000));
  // many addresses guessing: when every slot is held, a new address is held too
  LoginGuard m;
  for (uint32_t ip = 1; ip <= LoginGuard::kSlots; ip++)
    for (int i = 0; i < 5; i++) m.failed(ip, 1000);
  TEST_ASSERT_TRUE(m.held(0x0A0014FF, 1000));
  TEST_ASSERT_FALSE(m.held(0x0A0014FF, 1000 + LoginGuard::kHoldMs));
  // a new admin password: 8 characters or more; one already set keeps working
  TEST_ASSERT_FALSE(adminPassOk("", "short"));
  TEST_ASSERT_TRUE(adminPassOk("", "long-enough"));
  TEST_ASSERT_TRUE(adminPassOk("old", "old"));
  TEST_ASSERT_TRUE(adminPassOk("old", ""));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_no_password);
  RUN_TEST(test_with_password);
  RUN_TEST(test_locked_page);
  RUN_TEST(test_private_origin);
  RUN_TEST(test_origin_allowed);
  RUN_TEST(test_local_host);
  RUN_TEST(test_text_from_the_network);
  RUN_TEST(test_default_ap_password);
  RUN_TEST(test_adoptable);
  RUN_TEST(test_settings_that_hand_the_node_over);
  RUN_TEST(test_login_guard);
  return UNITY_END();
}
