#include "net.h"

#include <ESPmDNS.h>
#include <cstring>
#include <WiFi.h>
#include "aether/access.h"
#ifdef AETHER_ETH
#include <ETH.h>
#endif

namespace aether {

namespace {
// Join the strongest access point of the network (0.37.1): every channel is looked at, and of the
// access points with that name the one heard best is taken. (The default joined the first one
// found, so on a campus with many access points a node could sit on a far one at -85 dBm with a
// near one in reach.)
void joinWifi(const char *ssid, const char *pass) {
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
  WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
  WiFi.begin(ssid, pass);
}
#ifdef AETHER_ETH
volatile bool g_ethUp = false;
bool g_ethFixed = false;  // a fixed address: up as soon as the cable is
void onEthEvent(WiFiEvent_t e) {
  if (e == ARDUINO_EVENT_ETH_GOT_IP) g_ethUp = true;
  if (e == ARDUINO_EVENT_ETH_CONNECTED && g_ethFixed) g_ethUp = true;
  if (e == ARDUINO_EVENT_ETH_DISCONNECTED || e == ARDUINO_EVENT_ETH_STOP) g_ethUp = false;
}
#endif
// A wired node with a fixed address keeps its start-up access point this long, so one given a
// wrong address can still be reached (after a power cycle) and put right
constexpr uint32_t kFixedGraceMs = 180000;
IPAddress ipOf(const std::string &s) {
  IPAddress a;
  a.fromString(s.c_str());
  return a;
}
}  // namespace

bool Net::ethUp() const {
#ifdef AETHER_ETH
  return g_ethUp;
#else
  return false;
#endif
}

void Net::begin(const NodeConfig &cfg) {
  cfg_ = cfg;
  live_ = &cfg;
  startMs_ = millis();
  WiFi.persistent(false);  // our own settings store holds the credentials
  WiFi.setHostname(cfg_.name.c_str());
  const bool fixed = !cfg_.staticIp.empty();
  const IPAddress fip = ipOf(cfg_.staticIp), fgw = ipOf(cfg_.staticGateway), fmask = ipOf(cfg_.staticMask),
                  fdns = ipOf(cfg_.staticDns.empty() ? cfg_.staticGateway : cfg_.staticDns);
#ifdef AETHER_ETH
  g_ethFixed = fixed;
  WiFi.onEvent(onEthEvent);
  // WT32-ETH01: LAN8720 at PHY address 1, power on GPIO16, MDC 23, MDIO 18, clock in on GPIO0
  ETH.begin(1, 16, 23, 18, ETH_PHY_LAN8720, ETH_CLOCK_GPIO0_IN);
  ETH.setHostname(cfg_.name.c_str());
  if (fixed) ETH.config(fip, fgw, fmask, fdns);  // (after begin, in this Arduino core)
#endif
  if (cfg_.forceAp || cfg_.wifiSsid.empty()) {
    startAp();
#ifdef AETHER_ETH
  } else if (fixed) {
    // A wired node with a fixed address and a Wi-Fi network set: its access point is up for the
    // first 3 minutes all the same (the way back in if the address was wrong for this network; it
    // used not to come up at all here). The Wi-Fi is tried by the fallback, below.
    wifiTried_ = true;
    startAp();
#endif
  } else {
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
#ifndef AETHER_ETH
    if (fixed) WiFi.config(fip, fgw, fmask, fdns);
#endif
    joinWifi(cfg_.wifiSsid.c_str(), cfg_.wifiPass.c_str());
    wifiTried_ = true;
  }
}

std::string Net::clusterApSsid(const NodeConfig &c) {
  std::string s = "AetherNode " + c.clusterName;
  if (s.size() > 32) s.resize(32);
  return s;
}

std::string Net::clusterApPass(const NodeConfig &c) {
  // One chosen on Setup, or the default every node starts with (0.30.1: it used to be made from
  // the cluster key, which nobody could guess at a new site, or remember)
  return c.clusterApPass.empty() ? std::string(access::kDefaultApPass) : c.clusterApPass;
}

void Net::startAccessPoint() {
  manualAp_ = true;
  startAp();
}

void Net::startAp() {
  if (apOn_) return;
  WiFi.mode(wifiTried_ ? WIFI_AP_STA : WIFI_AP);
  // In a cluster: the cluster's network, on its channel (the cluster link shares the radio)
  const NodeConfig &now = live_ ? *live_ : cfg_;
  const bool cl = !now.clusterName.empty();
  apSsid_ = cl ? clusterApSsid(now) : cfg_.name;
  apPassNow_ = cl ? clusterApPass(now) : now.apPass;
  WiFi.softAP(apSsid_.c_str(), apPassNow_.c_str(), cl ? now.clusterChannel : 1);
  dns_.start(53, "*", WiFi.softAPIP());
  apOn_ = true;
  if (wifiTried_ && WiFi.status() != WL_CONNECTED) {
    // Looking for a missing network all the time makes the access point hop channels: from here
    // the Wi-Fi is tried now and then instead (net_policy.h). (Only when the Wi-Fi is away: an
    // access point started by hand with BOOT used to take the node off a working Wi-Fi too, and
    // it never looked for it again until it was restarted.)
    WiFi.setAutoReconnect(false);
    WiFi.disconnect();
  }
}

void Net::settingsChanged() {
  if (!apOn_ || !live_ || live_->clusterName.empty() || apSsid_ != clusterApSsid(*live_)) return;
  const std::string p = clusterApPass(*live_);
  if (p == apPassNow_) return;
  apPassNow_ = p;
  WiFi.softAP(apSsid_.c_str(), apPassNow_.c_str(), live_->clusterChannel);
}

std::string Net::join(const std::string &ssid, const std::string &pass) {
  if (!apOn_ || mode_ != Mode::AccessPoint) return "the node is already on a network: save the settings instead";
  if (join_.busy()) return "already joining a network";
  if (cfg_.forceAp) return "Always start the access point is on: save the settings instead";
  if (!cfg_.staticIp.empty()) return "a fixed address is set: save the settings instead";
  if (live_ && !live_->clusterName.empty()) return "in a cluster: use Use on every member";
  if (manualAp_) return "the access point was opened with the button: save the settings instead";
  WiFi.scanDelete();
  probing_ = false;
  WiFi.mode(WIFI_AP_STA);       // (the access point stays up)
  WiFi.setAutoReconnect(false);  // a wrong password is given up after a while, not tried for ever
  joinWifi(ssid.c_str(), pass.c_str());
  joinSsid_ = ssid;
  joinPass_ = pass;
  joinWhy_ = "";
  join_.start(millis());
  return "";
}

bool Net::takeJoined(std::string &ssid, std::string &pass) {
  if (!joinedPending_) return false;
  joinedPending_ = false;
  ssid = joinSsid_;
  pass = joinPass_;
  joinPass_.clear();
  return true;
}

void Net::stopAp() {
  dns_.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);  // (the radio stays on for the cluster link)
  apOn_ = false;
}

void Net::loop() {
  const uint32_t now = millis();
  // (the address too: when a router drops a node a certain way the driver's status stays
  // "connected", and with nothing seen to be wrong nothing was tried until the node restarted
  // itself a minute later)
  const bool staUp = WiFi.status() == WL_CONNECTED && (WiFiGenericClass::getStatusBits() & STA_HAS_IP_BIT) != 0;
#ifdef AETHER_ETH
  const bool ethUp = g_ethUp;
#else
  const bool ethUp = false;
#endif

  // Where the Wi-Fi is, for a quick try at it later
  if (staUp && !staWasUp_) {
    if (const uint8_t *bssid = WiFi.BSSID()) {
      memcpy(lastBssid_, bssid, 6);
      lastChannel_ = static_cast<uint8_t>(WiFi.channel());
      haveKnown_ = lastChannel_ >= 1 && lastChannel_ <= 13;
    }
  }
  staWasUp_ = staUp;

  // Joining a Wi-Fi from the access point (net_policy::WifiJoin)
  switch (join_.step(now, staUp)) {
    case net_policy::WifiJoin::Do::Save:
      cfg_.wifiSsid = joinSsid_;  // (for the fallback's tries from here on)
      cfg_.wifiPass = joinPass_;
      wifiTried_ = true;
      joinedPending_ = true;  // the caller saves it (takeJoined)
      WiFi.setAutoReconnect(true);
      break;
    case net_policy::WifiJoin::Do::GiveUp:
      joinWhy_ = WiFi.status() == WL_NO_SSID_AVAIL ? "the network wasn't found" : "it didn't let the node in (check the password)";
      joinPass_.clear();
      WiFi.disconnect();
      WiFi.mode(wifiTried_ ? WIFI_AP_STA : WIFI_AP);  // as before the join
      break;
    case net_policy::WifiJoin::Do::CloseAp:
      if (staUp && !manualAp_) stopAp();  // the phone goes back to its own Wi-Fi
      break;
    default:
      break;
  }

#ifdef AETHER_ETH
  // On the wire: the access point isn't needed. (It stayed up for ever beside the cable.) It comes
  // back if the cable goes; the Wi-Fi radio stays on for the cluster link.
  if (ethUp && apOn_ && !cfg_.forceAp && !manualAp_ && (cfg_.staticIp.empty() || now - startMs_ >= kFixedGraceMs)) stopAp();
#endif

  // The Wi-Fi came back, or went away (net_policy.h)
  // (not while joining from the access point: the access point stays up until the join closes it)
  if (wifiTried_ && !cfg_.forceAp && !join_.busy()) {  // (also beside an access point started by hand: that one just isn't closed)
    net_policy::WifiFallback::In in;
    in.nowMs = now;
    in.wired = ethUp;  // on the cable: no access point, and the Wi-Fi is only tried now and then
    in.staUp = staUp;
    in.apOn = apOn_;
    in.apClients = apOn_ ? static_cast<uint8_t>(WiFi.softAPgetStationNum()) : 0;
    in.fallbackMs = cfg_.apFallbackS * 1000UL;
    using Do = net_policy::WifiFallback::Do;
    switch (fallback_.step(in)) {
      case Do::Quiet:
        WiFi.setAutoReconnect(false);
        WiFi.disconnect();
        break;
      case Do::StartAp:
        startAp();
        break;
      case Do::StopAp:
        if (!ethUp && !manualAp_) stopAp();  // (on the cable the access point is handled above; one started by hand stays)
        break;
      case Do::TryKnown:
        if (haveKnown_) {
          if (static_cast<int32_t>(now - probeHoldUntil_) < 0 || WiFi.scanComplete() == WIFI_SCAN_RUNNING) break;  // the page is scanning
          WiFi.scanDelete();
          WiFi.scanNetworks(true, true, false, 120, lastChannel_, cfg_.wifiSsid.c_str());
          probing_ = true;
          probeAt_ = now;
          break;
        }
        [[fallthrough]];
      case Do::TryAny:
        joinWifi(cfg_.wifiSsid.c_str(), cfg_.wifiPass.c_str());
        break;
      case Do::StopTrying:
        WiFi.disconnect();
        break;
      default:
        break;
    }
  }

  if (probing_) {  // the look on one channel has an answer: join only if the network is there
    const int found = WiFi.scanComplete();
    if (found != WIFI_SCAN_RUNNING) {
      probing_ = false;
      bool there = false;
      for (int i = 0; i < found; i++) there = there || WiFi.SSID(i) == cfg_.wifiSsid.c_str();
      WiFi.scanDelete();
      if (there && !staUp) joinWifi(cfg_.wifiSsid.c_str(), cfg_.wifiPass.c_str());  // the strongest, not the last one
    } else if (now - probeAt_ > 3000) {
      probing_ = false;
    }
  }

  const Mode m = ethUp ? Mode::Ethernet : staUp ? Mode::Wifi : apOn_ ? Mode::AccessPoint : Mode::Connecting;
  // No Wi-Fi network set and nothing else up (a wired node with its cable out): the access point
  if (!wifiTried_ && m == Mode::Connecting && !apOn_ && now - startMs_ >= cfg_.apFallbackS * 1000UL) startAp();

  if (apOn_) dns_.processNextRequest();
  if (m != mode_) setMode(m);
}

void Net::setMode(Mode m) {
  mode_ = m;
  gen_++;
  MDNS.end();
  if (m != Mode::Connecting && MDNS.begin(cfg_.name.c_str())) MDNS.addService("http", "tcp", 80);
}

const char *Net::modeName() const {
  switch (mode_) {
    case Mode::Wifi: return "wifi";
    case Mode::Ethernet: return "ethernet";
    case Mode::AccessPoint: return "access-point";
    default: return "connecting";
  }
}

IPAddress Net::ip() const {
#ifdef AETHER_ETH
  if (mode_ == Mode::Ethernet) return ETH.localIP();
#endif
  if (mode_ == Mode::Wifi) return WiFi.localIP();
  if (apOn_) return WiFi.softAPIP();
  return IPAddress();
}

int Net::rssi() const { return WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0; }

String Net::ssid() const { return WiFi.status() == WL_CONNECTED ? WiFi.SSID() : String(); }

void Net::mac(uint8_t out[6]) const {
#ifdef AETHER_ETH
  if (mode_ == Mode::Ethernet) {
    ETH.macAddress(out);
    return;
  }
#endif
  WiFi.macAddress(out);
}

}  // namespace aether
