// Network decisions that don't need the network to test: what a node does when its Wi-Fi goes
// away, and whether a fixed address makes sense. Pure C++; net.cpp does what these say.
#pragma once

#include <cstdint>
#include <string>

namespace aether {
namespace net_policy {

// ---- a fixed address ---------------------------------------------------------------------------
// "a.b.c.d", four numbers 0-255 -> a in the top byte. False for anything else.
bool parseIp4(const std::string &s, uint32_t &out);
// All four blank: the address comes from the network (DHCP). Otherwise the address, the mask and
// the gateway are all needed and must agree (a real mask, the gateway on the same subnet, the
// address not the subnet's own or its broadcast); the DNS server is optional. `err` says what's wrong.
bool validStatic(const std::string &ip, const std::string &mask, const std::string &gateway, const std::string &dns,
                 std::string &err);

// ---- Wi-Fi that goes away -----------------------------------------------------------------------
// A node that can't join its Wi-Fi opens its own access point, so there's always a way in. That
// used to happen the moment the Wi-Fi dropped (the timer it waited on was only ever started at
// boot), and once on its access point the node looked for the Wi-Fi 15 s in every 60, and not at
// all while a phone was connected to it: a router restarting mid-show took the nodes off the
// network for minutes.
//
// Now a node that has been on the Wi-Fi since it started waits kRejoinGraceMs for it to come back
// before it opens the access point, trying every kQuickMs meanwhile; one that has never joined (a
// wrong password, a network that isn't there) opens it after the configured time, as before. On
// the access point it keeps trying, whoever is connected: every kRetryMs, or every kRetryBusyMs
// while someone is using the access point (a try can interrupt them).
//
// The tries look where the Wi-Fi was last seen: one channel, which is the channel the cluster
// link is on, so the radio doesn't leave it. Left to itself the Wi-Fi driver looks on every
// channel without a pause, and a node doing that hears little of the cluster: its lights would
// stop following the leader for as long as the router was away. Every sixth try (every third on
// the access point) looks everywhere, in case the network came back on another channel.
class WifiFallback {
 public:
  static constexpr uint32_t kRejoinGraceMs = 180000;
  static constexpr uint32_t kQuickMs = 5000, kFirstTryMs = 500;
  static constexpr uint32_t kRetryMs = 30000, kRetryBusyMs = 120000;
  static constexpr uint32_t kTryMs = 15000, kTryBusyMs = 8000;

  struct In {
    uint32_t nowMs = 0;
    bool staUp = false;      // joined to the Wi-Fi
    bool apOn = false;       // the node's own access point is up
    uint8_t apClients = 0;   // devices connected to it
    uint32_t fallbackMs = 30000;  // the setting: how long a node that has never joined waits
    // The cable is up (a wired node that also has a Wi-Fi network set). The Wi-Fi is then a
    // second way in and no access point is wanted, but the driver's non-stop search still has to
    // be stopped: it used not to be, so where that network wasn't on air the node left the
    // cluster's channel all the time and heard little of the cluster. The network is tried for
    // kTryBusyMs every kRetryBusyMs instead.
    bool wired = false;
  };
  enum class Do : uint8_t {
    None,
    Quiet,       // just lost the Wi-Fi: stop the driver's own non-stop search (the tries below replace it)
    StartAp,     // open the access point (and stop the background rejoining: it makes the access point hop channels)
    StopAp,      // back on the Wi-Fi: the access point isn't needed
    TryKnown,    // try the Wi-Fi where it was last seen (one channel: quick, and doesn't disturb the access point)
    TryAny,      // try it wherever it is (every third try: it may have changed channel)
    StopTrying,  // that try is over
  };
  Do step(const In &in);
  bool joinedBefore() const { return joined_; }

 private:
  bool joined_ = false, trying_ = false, quiet_ = false;
  uint32_t lostAt_ = 0, lastTry_ = 0, tries_ = 0;
};

// ---- joining a Wi-Fi from the node's own access point ------------------------------------------
// First set-up: a phone on the node's access point picks the Wi-Fi. The node used to save it and
// restart, which dropped the phone with no way to learn the node's new address. Now it joins with
// its access point still up (no restart). Once joined it saves the network (Save) and says its
// address in the status, and kCloseMs later closes the access point (CloseAp): the phone goes back
// to its own Wi-Fi and the page opens the node there. A network it can't join within kJoinMs (a
// wrong password, out of range) is given up (GiveUp): nothing is saved and the node stays on its
// access point as it was. The result stays in the status for kShowMs.
class WifiJoin {
 public:
  static constexpr uint32_t kJoinMs = 25000, kCloseMs = 30000, kShowMs = 600000;
  enum class State : uint8_t { None, Joining, Joined, Failed };
  enum class Do : uint8_t { None, Save, GiveUp, CloseAp };
  // False while one is under way (joining, or joined with the access point not yet closed)
  bool start(uint32_t nowMs);
  Do step(uint32_t nowMs, bool staUp);
  State state() const { return state_; }
  bool busy() const { return state_ == State::Joining || (state_ == State::Joined && !closed_); }
  // ms until the access point closes: joined and not yet closed, else 0
  uint32_t closeInMs(uint32_t nowMs) const;

 private:
  State state_ = State::None;
  bool closed_ = false;
  uint32_t at_ = 0;
};

// ---- a Wi-Fi trial's result (src/wifi_trial) ---------------------------------------------------
// Reported on the boot it happened in and the next one (going back to the old network restarts
// the node), then no more. A-133: it was reported on every boot for ever, and the Setup tab said
// "Couldn't join" after every restart. `res` is what's stored: 0 none, 1 joined, 2 back on the old
// network, with kTrialShown added once a boot has reported it. Returns what this boot reports (0,
// 1 or 2) and sets `store` to what to keep.
constexpr uint8_t kTrialShown = 0x80;
uint8_t trialResultAtBoot(bool trying, uint8_t res, uint8_t &store);

// ---- a node that can't send --------------------------------------------------------------------
// Each heartbeat says whether it went out. On the Wi-Fi or a cable with an address, none for
// kStuckMs means the node can't recover by itself (seen: every send failing for lack of memory,
// the page and the cluster silent), and it restarts (diag::netStuck). With no link, or on its own
// access point, a failed send says nothing about the node: the time starts over. So does a loop
// that paused for longer than kPauseMs (an update). A-132: it was armed on the Wi-Fi only, so a
// wired node in that state never restarted.
class SendWatch {
 public:
  static constexpr uint32_t kStuckMs = 60000, kPauseMs = 15000;
  // How long nothing has gone out (ms) once that's kStuckMs or more; else 0
  uint32_t beat(uint32_t now, bool sent, bool linkUp);

 private:
  uint32_t last_ = 0, lastBeat_ = 0;
};

}  // namespace net_policy
}  // namespace aether
