// What a node does when its Wi-Fi goes away, and whether a fixed address makes sense.
#include <unity.h>

#include <string>

#include "aether/config.h"
#include "aether/net_policy.h"

using namespace aether;
using namespace aether::net_policy;
using Do = WifiFallback::Do;

void setUp() {}
void tearDown() {}

static WifiFallback::In in(uint32_t now, bool staUp, bool apOn, uint8_t clients = 0) {
  WifiFallback::In i;
  i.nowMs = now, i.staUp = staUp, i.apOn = apOn, i.apClients = clients, i.fallbackMs = 30000;
  return i;
}

// A node that has never joined (wrong password, network not there): its access point after the
// configured 30 s, as before, and the driver's own search is left running until then
static void test_never_joined_opens_the_access_point_after_the_setting() {
  WifiFallback f;
  for (uint32_t t = 1000; t < 31000; t += 100) TEST_ASSERT_TRUE(f.step(in(t, false, false)) == Do::None);
  TEST_ASSERT_TRUE(f.step(in(31000, false, false)) == Do::StartAp);
  TEST_ASSERT_FALSE(f.joinedBefore());
}

// The case that took the nodes off the network for minutes: the Wi-Fi drops on a node that was
// on it. It used to open its access point at once. Now it waits 3 minutes, trying the channel it
// knows every 5 s (and every channel on each sixth try), and is back within seconds of the
// network returning.
static void test_a_drop_is_waited_out_with_quick_tries() {
  WifiFallback f;
  TEST_ASSERT_TRUE(f.step(in(1000, true, false)) == Do::None);
  TEST_ASSERT_TRUE(f.joinedBefore());
  const uint32_t lost = 600000;
  TEST_ASSERT_TRUE(f.step(in(lost, false, false)) == Do::Quiet);  // the driver's non-stop search is stopped
  int known = 0, any = 0;
  uint32_t first = 0, apAt = 0;
  for (uint32_t t = lost + 100; t <= lost + 200000 && !apAt; t += 100) {
    const Do d = f.step(in(t, false, false));
    if (d == Do::TryKnown) known++;
    if (d == Do::TryAny) any++;
    if ((d == Do::TryKnown || d == Do::TryAny) && !first) first = t;
    if (d == Do::StartAp) apAt = t;
    TEST_ASSERT_TRUE(d != Do::Quiet && d != Do::StopAp && d != Do::StopTrying);
  }
  TEST_ASSERT_EQUAL_UINT32(lost + 500, first);       // most drops are short: the first try comes soon
  TEST_ASSERT_EQUAL_UINT32(lost + 180000, apAt);     // 3 minutes, not at once
  TEST_ASSERT_EQUAL(36, known + any);                // every 5 s
  TEST_ASSERT_EQUAL(6, any);                         // each sixth looks on every channel
}

static void test_back_on_the_wifi_during_the_wait() {
  WifiFallback f;
  f.step(in(1000, true, false));
  TEST_ASSERT_TRUE(f.step(in(50000, false, false)) == Do::Quiet);
  TEST_ASSERT_TRUE(f.step(in(50500, false, false)) == Do::TryKnown);
  TEST_ASSERT_TRUE(f.step(in(52000, true, false)) == Do::None);  // joined: nothing more to do
  // and a later drop starts over: its own 3 minutes, its own first quick try
  TEST_ASSERT_TRUE(f.step(in(900000, false, false)) == Do::Quiet);
  TEST_ASSERT_TRUE(f.step(in(900400, false, false)) == Do::None);
  TEST_ASSERT_TRUE(f.step(in(900500, false, false)) == Do::TryKnown);
  for (uint32_t t = 900600; t < 900000 + 180000; t += 100) TEST_ASSERT_TRUE(f.step(in(t, false, false)) != Do::StartAp);
  TEST_ASSERT_TRUE(f.step(in(900000 + 180000, false, false)) == Do::StartAp);
}

// On its access point it keeps looking for the Wi-Fi: every 30 s for 15 s, and with a phone
// connected (it used not to look at all then) every 2 minutes for 8 s. When it joins, the access
// point goes.
static void test_on_the_access_point_it_keeps_trying() {
  WifiFallback f;
  uint32_t t = 1000;
  for (; f.step(in(t, false, false)) != Do::StartAp; t += 100) TEST_ASSERT_TRUE(t < 40000);
  const uint32_t ap = t;
  // nobody connected
  Do seq[6];
  uint32_t at[6];
  int n = 0;
  for (t = ap + 100; n < 6; t += 100) {
    const Do d = f.step(in(t, false, true, 0));
    if (d != Do::None) seq[n] = d, at[n] = t, n++;
    TEST_ASSERT_TRUE(t < ap + 400000);
  }
  TEST_ASSERT_TRUE(seq[0] == Do::TryKnown && at[0] == ap + 30000);
  TEST_ASSERT_TRUE(seq[1] == Do::StopTrying && at[1] == ap + 45000);
  TEST_ASSERT_TRUE(seq[2] == Do::TryKnown && at[2] == ap + 75000);
  TEST_ASSERT_TRUE(seq[3] == Do::StopTrying);
  TEST_ASSERT_TRUE(seq[4] == Do::TryAny);  // each third try looks on every channel
  TEST_ASSERT_TRUE(seq[5] == Do::StopTrying);
  // a phone on the access point: still tried, less often and for less long
  const uint32_t busy = t;
  uint32_t tryAt = 0, stopAt = 0;
  for (; !stopAt; t += 100) {
    const Do d = f.step(in(t, false, true, 1));
    if ((d == Do::TryKnown || d == Do::TryAny) && !tryAt) tryAt = t;
    if (d == Do::StopTrying) stopAt = t;
    TEST_ASSERT_TRUE(t < busy + 400000);
  }
  TEST_ASSERT_TRUE(tryAt != 0);
  TEST_ASSERT_UINT32_WITHIN(200, 120000, tryAt - at[5]);
  TEST_ASSERT_EQUAL_UINT32(8000, stopAt - tryAt);
  // the Wi-Fi is back
  TEST_ASSERT_TRUE(f.step(in(t, true, true, 1)) == Do::StopAp);
  TEST_ASSERT_TRUE(f.step(in(t + 100, true, false)) == Do::None);
}

// Across the 49.7-day wrap of the millisecond clock
// A wired node that also has a Wi-Fi network set. On the cable no access point is opened, and the
// driver's own non-stop search is stopped all the same (it used not to be: where the network
// wasn't on air the node was off the cluster's channel most of the time). The Wi-Fi is tried for
// 8 s every 2 minutes.
static void test_on_the_cable_the_wifi_is_tried_now_and_then() {
  auto wired = [](uint32_t now, bool staUp) {
    WifiFallback::In i = in(now, staUp, false);
    i.wired = true;
    return i;
  };
  WifiFallback f;
  int quiet = 0, tries = 0, stops = 0;
  uint32_t quietAt = 0, firstTry = 0, tryAt = 0, busyMs = 0;
  for (uint32_t t = 1000; t < 1000 + 20 * 60000; t += 100) {  // 20 minutes with the network nowhere
    const Do d = f.step(wired(t, false));
    TEST_ASSERT_TRUE(d != Do::StartAp && d != Do::StopAp);
    if (d == Do::Quiet) quiet++, quietAt = t;
    if (d == Do::TryKnown || d == Do::TryAny) {
      tries++, tryAt = t;
      if (!firstTry) firstTry = t;
    }
    if (d == Do::StopTrying) stops++, busyMs += t - tryAt;
  }
  TEST_ASSERT_EQUAL(1, quiet);
  TEST_ASSERT_EQUAL_UINT32(1000 + 30000, quietAt);  // after the usual 30 s of looking at a start
  TEST_ASSERT_EQUAL_UINT32(quietAt + 120000, firstTry);
  TEST_ASSERT_TRUE(tries >= 8 && tries <= 10);
  TEST_ASSERT_EQUAL(tries, stops);
  TEST_ASSERT_EQUAL_UINT32(8000u * stops, busyMs);  // 8 s in every 128: the cluster link has the radio the rest of the time
  // it joins on one of the tries: nothing more to do, and no access point to close
  TEST_ASSERT_TRUE(f.step(wired(2000000, true)) == Do::None);
  // the Wi-Fi drops again: quiet at once, tried two minutes later
  TEST_ASSERT_TRUE(f.step(wired(2100000, false)) == Do::Quiet);
  TEST_ASSERT_TRUE(f.step(wired(2100000 + 119900, false)) == Do::None);
  TEST_ASSERT_TRUE(f.step(wired(2100000 + 120000, false)) == Do::TryKnown);
  // the cable comes out with the Wi-Fi still away: now it needs its access point
  TEST_ASSERT_TRUE(f.step(in(2100000 + 181000, false, false)) == Do::StartAp);
}

static void test_across_the_clock_wrap() {
  WifiFallback f;
  f.step(in(1000, true, false));
  const uint32_t lost = 0xFFFFFFFFu - 60000;  // a minute before the wrap
  TEST_ASSERT_TRUE(f.step(in(lost, false, false)) == Do::Quiet);
  int tries = 0;
  uint32_t apAfter = 0;
  for (uint32_t dt = 100; dt <= 200000 && !apAfter; dt += 100) {
    const Do d = f.step(in(lost + dt, false, false));
    tries += d == Do::TryKnown || d == Do::TryAny;
    if (d == Do::StartAp) apAfter = dt;
  }
  TEST_ASSERT_EQUAL_UINT32(180000, apAfter);
  TEST_ASSERT_EQUAL(36, tries);
}

// A-132: a minute of failed sends with a link up (Wi-Fi or cable) is stuck; with no link, never;
// a paused loop starts the minute over
static void test_send_watch() {
  using net_policy::SendWatch;
  SendWatch w;
  uint32_t t = 1000;
  TEST_ASSERT_EQUAL_UINT32(0, w.beat(t, true, true));
  for (int i = 0; i < 11; i++) TEST_ASSERT_EQUAL_UINT32(0, w.beat(t += 5000, false, true));  // 55 s
  TEST_ASSERT_EQUAL_UINT32(60000, w.beat(t += 5000, false, true));
  // the link down (a cable out): failed sends say nothing about the node
  SendWatch d;
  t = 0xFFFF0000u;  // (over the clock's wrap too)
  d.beat(t, true, true);
  for (int i = 0; i < 40; i++) TEST_ASSERT_EQUAL_UINT32(0, d.beat(t += 5000, false, false));
  for (int i = 0; i < 11; i++) TEST_ASSERT_EQUAL_UINT32(0, d.beat(t += 5000, false, true));  // from when it came up
  TEST_ASSERT_TRUE(d.beat(t += 5000, false, true) >= SendWatch::kStuckMs);
  // a sent one starts it over; so does a loop paused for an update
  SendWatch p;
  t = 0;
  p.beat(t, true, true);
  for (int i = 0; i < 6; i++) p.beat(t += 5000, false, true);  // 30 s
  TEST_ASSERT_EQUAL_UINT32(0, p.beat(t += 40000, false, true));  // the pause
  for (int i = 0; i < 11; i++) TEST_ASSERT_EQUAL_UINT32(0, p.beat(t += 5000, false, true));
  TEST_ASSERT_TRUE(p.beat(t += 5000, false, true) >= SendWatch::kStuckMs);
  TEST_ASSERT_EQUAL_UINT32(0, p.beat(t += 5000, true, true));
  TEST_ASSERT_EQUAL_UINT32(0, p.beat(t += 5000, false, true));
}

// A-133: a Wi-Fi trial's result is reported on the boot after it, then not again
static void test_trial_result_once() {
  using net_policy::trialResultAtBoot;
  uint8_t store = 0;
  TEST_ASSERT_EQUAL(0, trialResultAtBoot(true, 0, store));  // trying
  TEST_ASSERT_EQUAL(0, store);
  // back on the old network (stored as 2, then the restart)
  TEST_ASSERT_EQUAL(2, trialResultAtBoot(false, 2, store));
  TEST_ASSERT_EQUAL(2 | net_policy::kTrialShown, store);
  TEST_ASSERT_EQUAL(0, trialResultAtBoot(false, store, store));  // the boot after: none
  TEST_ASSERT_EQUAL(0, store);
  TEST_ASSERT_EQUAL(0, trialResultAtBoot(false, store, store));
  // joined (no restart): the next boot says so once
  TEST_ASSERT_EQUAL(1, trialResultAtBoot(false, 1, store));
  TEST_ASSERT_EQUAL(0, trialResultAtBoot(false, store, store));
}

static void test_ip4() {
  uint32_t v = 0;
  TEST_ASSERT_TRUE(parseIp4("10.0.20.50", v));
  TEST_ASSERT_EQUAL_HEX32(0x0A001432, v);
  TEST_ASSERT_TRUE(parseIp4("255.255.255.0", v));
  TEST_ASSERT_EQUAL_HEX32(0xFFFFFF00, v);
  for (const char *bad : {"", "10.0.20", "10.0.20.50.1", "10.0.20.256", "10.0.20.-1", "10.0.20.5 ", " 10.0.20.5", "10..20.5", "a.b.c.d", "10.0.20.0005", "10,0,20,5"})
    TEST_ASSERT_FALSE_MESSAGE(parseIp4(bad, v), bad);
}

static void test_fixed_address() {
  std::string err;
  TEST_ASSERT_TRUE(validStatic("", "", "", "", err));  // automatic
  TEST_ASSERT_TRUE_MESSAGE(validStatic("10.0.20.50", "255.255.255.0", "10.0.20.1", "", err), err.c_str());
  TEST_ASSERT_TRUE_MESSAGE(validStatic("192.168.1.200", "255.255.255.0", "192.168.1.1", "8.8.8.8", err), err.c_str());
  TEST_ASSERT_TRUE_MESSAGE(validStatic("172.16.5.9", "255.255.0.0", "172.16.0.1", "", err), err.c_str());
  // part of it missing
  TEST_ASSERT_FALSE(validStatic("10.0.20.50", "", "", "", err));
  TEST_ASSERT_FALSE(validStatic("10.0.20.50", "255.255.255.0", "", "", err));
  TEST_ASSERT_FALSE(validStatic("", "", "", "8.8.8.8", err));
  // not a mask
  TEST_ASSERT_FALSE(validStatic("10.0.20.50", "255.0.255.0", "10.0.20.1", "", err));
  TEST_ASSERT_FALSE(validStatic("10.0.20.50", "0.0.0.0", "10.0.20.1", "", err));
  TEST_ASSERT_FALSE(validStatic("10.0.20.50", "255.255.255.255", "10.0.20.50", "", err));
  TEST_ASSERT_FALSE(validStatic("10.0.20.50", "255.255.255.254", "10.0.20.51", "", err));
  // the gateway somewhere else
  TEST_ASSERT_FALSE(validStatic("10.0.20.50", "255.255.255.0", "10.0.21.1", "", err));
  // the subnet's own address, its broadcast address, the gateway's
  TEST_ASSERT_FALSE(validStatic("10.0.20.0", "255.255.255.0", "10.0.20.1", "", err));
  TEST_ASSERT_FALSE(validStatic("10.0.20.255", "255.255.255.0", "10.0.20.1", "", err));
  TEST_ASSERT_FALSE(validStatic("10.0.20.1", "255.255.255.0", "10.0.20.1", "", err));
  // not an address a node can have
  TEST_ASSERT_FALSE(validStatic("127.0.0.5", "255.255.255.0", "127.0.0.1", "", err));
  TEST_ASSERT_FALSE(validStatic("224.0.0.5", "255.255.255.0", "224.0.0.1", "", err));
  TEST_ASSERT_FALSE(validStatic("10.0.20.50", "255.255.255.0", "10.0.20.1", "dns.example", err));
}

// The settings keep it, refuse nonsense, never share it across a cluster, and the BOOT-button
// network reset clears it (a wrong fixed address is how a node gets lost)
static void test_fixed_address_in_the_settings() {
  NodeConfig c;
  std::string err;
  TEST_ASSERT_TRUE(applyConfigJson(R"({"staticIp":"10.0.20.50","staticMask":"255.255.255.0","staticGateway":"10.0.20.1"})", c, err));
  TEST_ASSERT_EQUAL_STRING("10.0.20.50", c.staticIp.c_str());
  NodeConfig back;
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(configToJson(c, true), back, err), err.c_str());
  TEST_ASSERT_EQUAL_STRING("10.0.20.50", back.staticIp.c_str());
  TEST_ASSERT_EQUAL_STRING("255.255.255.0", back.staticMask.c_str());
  TEST_ASSERT_EQUAL_STRING("10.0.20.1", back.staticGateway.c_str());
  TEST_ASSERT_TRUE(networkChanged(NodeConfig(), c));  // it needs a restart to take effect
  NodeConfig keep = c;
  TEST_ASSERT_FALSE(applyConfigJson(R"({"staticGateway":"10.0.99.1"})", keep, err));
  TEST_ASSERT_EQUAL_STRING("10.0.20.1", keep.staticGateway.c_str());  // refused, and nothing changed
  const std::string shared = sharedConfigJson(c);
  // none of the four goes to the cluster (the others would get a gateway with no address,
  // refuse the cluster's settings and stay out of step)
  for (const char *k : {"staticIp", "staticMask", "staticGateway", "staticDns", "10.0.20.50", "255.255.255.0", "10.0.20.1"})
    TEST_ASSERT_TRUE_MESSAGE(shared.find(k) == std::string::npos, k);
  // and none is taken from it
  NodeConfig member;
  TEST_ASSERT_TRUE_MESSAGE(applyConfigJson(R"({"staticIp":"10.0.20.60","staticMask":"255.255.255.0","staticGateway":"10.0.20.1","staticDns":"10.0.20.2"})", member, err), err.c_str());
  TEST_ASSERT_TRUE_MESSAGE(applySharedConfigJson(R"({"staticIp":"10.9.9.9","staticMask":"255.0.0.0","staticGateway":"10.9.9.1","staticDns":"8.8.8.8","sendMs":70})", member, err), err.c_str());
  TEST_ASSERT_EQUAL_STRING("10.0.20.60", member.staticIp.c_str());
  TEST_ASSERT_EQUAL_STRING("255.255.255.0", member.staticMask.c_str());
  TEST_ASSERT_EQUAL_STRING("10.0.20.1", member.staticGateway.c_str());
  TEST_ASSERT_EQUAL_STRING("10.0.20.2", member.staticDns.c_str());
  TEST_ASSERT_EQUAL(70, member.sendMs);
  resetNetwork(c);
  TEST_ASSERT_TRUE(c.staticIp.empty() && c.staticMask.empty() && c.staticGateway.empty() && c.staticDns.empty());
}

// Joining a Wi-Fi from the access point: saved once joined, the access point closed a few seconds
// later (not at once: the page needs to learn the address), and a network not joined in time given
// up with nothing saved
static void test_joining_from_the_access_point() {
  using J = WifiJoin;
  J j;
  TEST_ASSERT_TRUE(j.start(1000));
  TEST_ASSERT_FALSE(j.start(1100));  // one at a time
  TEST_ASSERT_TRUE(j.step(5000, false) == J::Do::None);
  TEST_ASSERT_TRUE(j.step(9000, true) == J::Do::Save);
  TEST_ASSERT_TRUE(j.state() == J::State::Joined);
  TEST_ASSERT_TRUE(j.busy());
  TEST_ASSERT_EQUAL_UINT32(J::kCloseMs, j.closeInMs(9000));
  TEST_ASSERT_TRUE(j.step(9000 + J::kCloseMs - 1, true) == J::Do::None);
  TEST_ASSERT_TRUE(j.step(9000 + J::kCloseMs, true) == J::Do::CloseAp);
  TEST_ASSERT_FALSE(j.busy());
  TEST_ASSERT_EQUAL_UINT32(0, j.closeInMs(9000 + J::kCloseMs));
  TEST_ASSERT_TRUE(j.step(9000 + J::kCloseMs + 1, true) == J::Do::None);  // once
  TEST_ASSERT_TRUE(j.state() == J::State::Joined);                        // still shown
  j.step(9000 + J::kShowMs, true);
  TEST_ASSERT_TRUE(j.state() == J::State::None);  // then no more

  J k;
  k.start(0);
  TEST_ASSERT_TRUE(k.step(J::kJoinMs - 1, false) == J::Do::None);
  TEST_ASSERT_TRUE(k.step(J::kJoinMs, false) == J::Do::GiveUp);
  TEST_ASSERT_TRUE(k.state() == J::State::Failed);
  TEST_ASSERT_FALSE(k.busy());
  TEST_ASSERT_TRUE(k.step(J::kJoinMs + 1, true) == J::Do::None);  // nothing saved after giving up
  TEST_ASSERT_TRUE(k.start(J::kJoinMs + 5000));                    // and it can be tried again
  TEST_ASSERT_TRUE(k.step(J::kJoinMs + 6000, true) == J::Do::Save);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_joining_from_the_access_point);
  RUN_TEST(test_never_joined_opens_the_access_point_after_the_setting);
  RUN_TEST(test_a_drop_is_waited_out_with_quick_tries);
  RUN_TEST(test_back_on_the_wifi_during_the_wait);
  RUN_TEST(test_on_the_access_point_it_keeps_trying);
  RUN_TEST(test_on_the_cable_the_wifi_is_tried_now_and_then);
  RUN_TEST(test_across_the_clock_wrap);
  RUN_TEST(test_ip4);
  RUN_TEST(test_fixed_address);
  RUN_TEST(test_fixed_address_in_the_settings);
  RUN_TEST(test_send_watch);
  RUN_TEST(test_trial_result_once);
  return UNITY_END();
}
