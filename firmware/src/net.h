// Network bring-up (SPEC "Network and connection modes"):
//   Ethernet if the board has it and the link is up (WT32-ETH01 build), else Wi-Fi client, else
//   the node's own access point after a timeout. Forced AP starts the access point at once.
// In access-point mode a captive DNS sends every name to the node, so a phone that joins the
// network opens the setup page by itself.
#pragma once

#include <Arduino.h>
#include <DNSServer.h>
#include <IPAddress.h>

#include "aether/config.h"
#include "aether/net_policy.h"

namespace aether {

class Net {
 public:
  enum class Mode : uint8_t { Connecting, Wifi, Ethernet, AccessPoint };

  void begin(const NodeConfig &cfg);
  void loop();
  void startAccessPoint();  // now, until restart (BOOT held 3 s): the Wi-Fi isn't looked for meanwhile

  Mode mode() const { return mode_; }
  const char *modeName() const;
  bool up() const { return mode_ != Mode::Connecting; }
  bool apOn() const { return apOn_; }
  // The page is about to scan for networks: the fallback's own look for the Wi-Fi (which uses
  // the same scanner) keeps out of the way for this long
  void holdProbes(uint32_t ms) { probeHoldUntil_ = millis() + ms; }
  IPAddress ip() const;
  // The cable is in and has an address (a wired board; false on the others)
  bool ethUp() const;
  bool dhcp() const { return cfg_.staticIp.empty(); }
  int rssi() const;
  String ssid() const;
  // The access point's name: the node's own, or in a cluster the one every member opens, so a
  // phone stays on "the show's network" whichever node it's near
  std::string apSsid() const { return apSsid_; }
  static std::string clusterApSsid(const NodeConfig &c);
  // The cluster access point's password: the one chosen (Setup > Nodes), or made from the key
  static std::string clusterApPass(const NodeConfig &c);
  // The settings changed: an open cluster access point takes a new password at once (whoever is
  // on it with the old one is dropped and rejoins with the new)
  void settingsChanged();
  // Join a Wi-Fi network with the access point still up (first set-up from the access point, no
  // restart; net_policy::WifiJoin). "" once started, else why it can't be.
  std::string join(const std::string &ssid, const std::string &pass);
  net_policy::WifiJoin::State joinState() const { return join_.state(); }
  uint32_t joinCloseInMs() const { return join_.closeInMs(millis()); }
  const std::string &joinSsid() const { return joinSsid_; }
  const char *joinWhy() const { return joinWhy_; }  // why it failed
  // Once, when a join has succeeded: the network for the caller to save
  bool takeJoined(std::string &ssid, std::string &pass);
  void mac(uint8_t out[6]) const;
  // Bumped every time the address changes, so UDP listeners know to restart
  uint32_t generation() const { return gen_; }

 private:
  void setMode(Mode m);
  void startAp();
  void stopAp();
  net_policy::WifiFallback fallback_;
  net_policy::WifiJoin join_;
  std::string joinSsid_, joinPass_;
  const char *joinWhy_ = "";
  bool joinedPending_ = false;
  bool manualAp_ = false;   // asked for by hand: stays until restart
  bool staWasUp_ = false;
  bool haveKnown_ = false;  // where the Wi-Fi was last seen, for a quick try
  // A try at the known place first looks whether the network is there: one channel, the one the
  // cluster link is on. Asked to join a network that isn't on air, the driver searches every
  // channel, and the node hears nothing of the cluster while it does.
  bool probing_ = false;
  uint32_t probeAt_ = 0, probeHoldUntil_ = 0;
  uint8_t lastChannel_ = 0;
  uint8_t lastBssid_[6] = {0};
  NodeConfig cfg_;  // as at the start: the name and the network settings only change with a restart
  // The settings as they are now, for what does change while running: the cluster's name, key
  // and channel. The access point used the copy above, so after the cluster had followed the
  // router to another channel a node that hadn't restarted since opened the cluster's access
  // point on the old one, and the members split.
  const NodeConfig *live_ = nullptr;
  Mode mode_ = Mode::Connecting;
  bool apOn_ = false;
  bool wifiTried_ = false;
  uint32_t startMs_ = 0;
  uint32_t gen_ = 0;
  DNSServer dns_;
  std::string apSsid_;
  std::string apPassNow_;  // what the open access point was started with
};

}  // namespace aether
