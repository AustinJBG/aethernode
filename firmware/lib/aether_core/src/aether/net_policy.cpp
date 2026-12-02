#include "net_policy.h"

#include <cctype>

namespace aether {
namespace net_policy {

bool parseIp4(const std::string &s, uint32_t &out) {
  size_t at = 0;
  uint32_t v = 0;
  for (int i = 0; i < 4; i++) {
    if (at >= s.size() || !isdigit(static_cast<unsigned char>(s[at]))) return false;
    uint32_t n = 0;
    int digits = 0;
    while (at < s.size() && isdigit(static_cast<unsigned char>(s[at])) && digits < 4) n = n * 10 + static_cast<uint32_t>(s[at++] - '0'), digits++;
    if (digits > 3 || n > 255) return false;
    v = (v << 8) | n;
    if (i < 3) {
      if (at >= s.size() || s[at] != '.') return false;
      at++;
    }
  }
  if (at != s.size()) return false;
  out = v;
  return true;
}

bool validStatic(const std::string &ip, const std::string &mask, const std::string &gateway, const std::string &dns,
                 std::string &err) {
  if (ip.empty() && mask.empty() && gateway.empty() && dns.empty()) return true;  // automatic
  uint32_t a = 0, m = 0, g = 0, d = 0;
  if (!parseIp4(ip, a) || !parseIp4(mask, m) || !parseIp4(gateway, g))
    return err = "fixed address: the address, the subnet mask and the gateway are all needed, as numbers like 10.0.20.50 (or leave all blank for automatic)", false;
  if (!dns.empty() && !parseIp4(dns, d)) return err = "fixed address: the DNS server isn't an address", false;
  // A mask is ones then zeros, and leaves room for more than the two reserved addresses
  const uint32_t inv = ~m;
  if (m == 0 || (inv & (inv + 1)) != 0 || inv < 3) return err = "fixed address: that isn't a subnet mask (255.255.255.0 is the usual one)", false;
  if ((a & m) != (g & m)) return err = "fixed address: the gateway isn't on the same subnet as the address", false;
  if ((a & inv) == 0 || (a & inv) == inv) return err = "fixed address: that address is the subnet's own or its broadcast address", false;
  if (a == g) return err = "fixed address: the address and the gateway are the same", false;
  if ((a >> 24) == 0 || (a >> 24) == 127 || (a >> 24) >= 224) return err = "fixed address: that isn't an address a node can have", false;
  return true;
}

WifiFallback::Do WifiFallback::step(const In &in) {
  if (in.staUp) {
    joined_ = true;
    lostAt_ = 0;
    trying_ = false;
    quiet_ = false;
    tries_ = 0;
    return in.apOn ? Do::StopAp : Do::None;
  }
  if (!lostAt_) lostAt_ = in.nowMs ? in.nowMs : 1;
  if (in.wired) {
    if (!quiet_) {
      // At a start the driver looks for the network as usual, for as long as the setting says
      if (!joined_ && in.nowMs - lostAt_ < in.fallbackMs) return Do::None;
      quiet_ = true;
      trying_ = false;
      lastTry_ = in.nowMs;
      return Do::Quiet;
    }
    if (!trying_) {
      if (in.nowMs - lastTry_ < kRetryBusyMs) return Do::None;
      trying_ = true;
      lastTry_ = in.nowMs;
      tries_++;
      return tries_ % 3 == 0 ? Do::TryAny : Do::TryKnown;
    }
    if (in.nowMs - lastTry_ < kTryBusyMs) return Do::None;
    trying_ = false;
    lastTry_ = in.nowMs;
    return Do::StopTrying;
  }
  if (!in.apOn) {
    const uint32_t grace = joined_ && kRejoinGraceMs > in.fallbackMs ? kRejoinGraceMs : in.fallbackMs;
    if (in.nowMs - lostAt_ >= grace) {
      lastTry_ = in.nowMs;
      trying_ = false;
      tries_ = 0;
      return Do::StartAp;
    }
    if (!joined_) return Do::None;  // never joined: the driver is still looking, as at every start
    if (!quiet_) {
      quiet_ = true;
      lastTry_ = in.nowMs - kQuickMs + kFirstTryMs;  // the first try comes soon: most drops are short
      return Do::Quiet;
    }
    if (in.nowMs - lastTry_ < kQuickMs) return Do::None;
    lastTry_ = in.nowMs;
    tries_++;
    return tries_ % 6 == 0 ? Do::TryAny : Do::TryKnown;
  }
  if (!trying_) {
    if (in.nowMs - lastTry_ < (in.apClients ? kRetryBusyMs : kRetryMs)) return Do::None;
    trying_ = true;
    lastTry_ = in.nowMs;
    tries_++;
    return tries_ % 3 == 0 ? Do::TryAny : Do::TryKnown;
  }
  if (in.nowMs - lastTry_ < (in.apClients ? kTryBusyMs : kTryMs)) return Do::None;
  trying_ = false;
  lastTry_ = in.nowMs;
  return Do::StopTrying;
}

bool WifiJoin::start(uint32_t nowMs) {
  if (busy()) return false;
  state_ = State::Joining;
  closed_ = false;
  at_ = nowMs;
  return true;
}

WifiJoin::Do WifiJoin::step(uint32_t nowMs, bool staUp) {
  const uint32_t since = nowMs - at_;
  switch (state_) {
    case State::Joining:
      if (staUp) {
        state_ = State::Joined;
        at_ = nowMs;
        return Do::Save;
      }
      if (since >= kJoinMs) {
        state_ = State::Failed;
        at_ = nowMs;
        return Do::GiveUp;
      }
      return Do::None;
    case State::Joined:
      if (!closed_) {
        if (since < kCloseMs) return Do::None;
        closed_ = true;
        return Do::CloseAp;
      }
      if (since >= kShowMs) state_ = State::None;
      return Do::None;
    case State::Failed:
      if (since >= kShowMs) state_ = State::None;
      return Do::None;
    default:
      return Do::None;
  }
}

uint32_t WifiJoin::closeInMs(uint32_t nowMs) const {
  if (state_ != State::Joined || closed_) return 0;
  const uint32_t since = nowMs - at_;
  return since >= kCloseMs ? 0 : kCloseMs - since;
}

uint8_t trialResultAtBoot(bool trying, uint8_t res, uint8_t &store) {
  store = res;
  if (trying) return 0;  // (start() cleared it)
  if (!res || (res & kTrialShown)) return store = 0, 0;
  store = static_cast<uint8_t>(res | kTrialShown);
  return res & 3;
}

uint32_t SendWatch::beat(uint32_t now, bool sent, bool linkUp) {
  if (lastBeat_ && now - lastBeat_ > kPauseMs) last_ = 0;
  lastBeat_ = now ? now : 1;
  if (sent || !linkUp || !last_) {
    last_ = now ? now : 1;
    return 0;
  }
  return now - last_ >= kStuckMs ? now - last_ : 0;
}

}  // namespace net_policy
}  // namespace aether
