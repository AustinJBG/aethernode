#include "wifi_trial.h"

#include <Arduino.h>
#include <Preferences.h>

#include "aether/net_policy.h"

namespace aether {
namespace wifi_trial {

namespace {
const char *kNs = "wifitry";
State g_state = State::None;
std::string g_ssid;
bool g_trying = false;
uint32_t g_resultAt = 0;  // when this boot's result came (millis)
}  // namespace

bool start(NodeConfig &cfg, const std::string &ssid, const std::string &pass, std::string &err) {
  NodeConfig next = cfg;
  next.wifiSsid = ssid;
  next.wifiPass = pass;
  next.forceAp = false;
  if (ssid.empty()) return err = "choose a Wi-Fi network", false;
  if (!validateConfig(next, err)) return false;
  Preferences p;
  if (!p.begin(kNs, false)) return err = "couldn't store the old network", false;
  p.putBool("on", true);
  p.putString("oldSsid", cfg.wifiSsid.c_str());
  p.putString("oldPass", cfg.wifiPass.c_str());
  p.putString("ssid", ssid.c_str());
  p.putUChar("res", 0);
  p.end();
  cfg = next;
  return true;
}

void onBoot() {
  Preferences p;
  if (!p.begin(kNs, false)) return;
  g_trying = p.getBool("on", false);
  g_ssid = p.getString("ssid", "").c_str();
  uint8_t store = 0;
  const uint8_t was = p.getUChar("res", 0);
  const uint8_t res = net_policy::trialResultAtBoot(g_trying, was, store);
  if (store != was) p.putUChar("res", store);
  p.end();
  g_resultAt = millis();
  g_state = g_trying ? State::Trying : res == 1 ? State::Joined : res == 2 ? State::Reverted : State::None;
}

int loop(NodeConfig &cfg, bool joined, uint32_t nowMs) {
  if (!g_trying) return 0;
  Preferences p;
  if (joined) {
    g_trying = false;
    g_state = State::Joined;
    g_resultAt = nowMs;
    if (p.begin(kNs, false)) {
      p.putBool("on", false);
      p.remove("oldPass");
      p.putUChar("res", 1);
      p.end();
    }
    return 1;
  }
  if (nowMs < kTryMs) return 0;
  g_trying = false;
  g_state = State::Reverted;
  if (!p.begin(kNs, false)) return 0;
  cfg.wifiSsid = p.getString("oldSsid", "").c_str();
  cfg.wifiPass = p.getString("oldPass", "").c_str();
  p.putBool("on", false);
  p.remove("oldPass");
  p.putUChar("res", 2);
  p.end();
  return -1;
}

State state() {
  if ((g_state == State::Joined || g_state == State::Reverted) && millis() - g_resultAt > kShowMs) return State::None;
  return g_state;
}

void forget() {
  Preferences p;
  if (p.begin(kNs, false)) {
    p.clear();
    p.end();
  }
  g_trying = false;
  g_state = State::None;
  g_ssid.clear();
}
const std::string &ssid() { return g_ssid; }

}  // namespace wifi_trial
}  // namespace aether
