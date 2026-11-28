// Trying a new Wi-Fi network safely: the node remembers the network it was on, restarts onto the
// new one, and if it hasn't joined within kTryMs it goes back to the old one by itself. Used to
// move a whole cluster to another network: a typo in the password can't strand any member.
#pragma once

#include <cstdint>
#include <string>

#include "aether/config.h"

namespace aether {
namespace wifi_trial {

constexpr uint32_t kTryMs = 90000;

enum class State : uint8_t { None, Trying, Joined, Reverted };

// Starts a trial: the current Wi-Fi is remembered and the new one put in cfg. The caller saves
// the settings and restarts. False (and cfg unchanged) if the new values aren't valid.
bool start(NodeConfig &cfg, const std::string &ssid, const std::string &pass, std::string &err);
// Call once at boot, after the settings are loaded
void onBoot();
// Every loop. Returns +1 once when the new network is joined, -1 once when the time is up and
// cfg holds the old network again (the caller saves and restarts), else 0.
int loop(NodeConfig &cfg, bool joined, uint32_t nowMs);
State state();
const std::string &ssid();  // the network tried

}  // namespace wifi_trial
}  // namespace aether
