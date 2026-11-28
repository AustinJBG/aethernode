#include "net.h"

#include <ESPmDNS.h>
#include <WiFi.h>
#ifdef AETHER_ETH
#include <ETH.h>
#endif

namespace aether {

namespace {
#ifdef AETHER_ETH
volatile bool g_ethUp = false;
void onEthEvent(WiFiEvent_t e) {
  if (e == ARDUINO_EVENT_ETH_GOT_IP) g_ethUp = true;
  if (e == ARDUINO_EVENT_ETH_DISCONNECTED || e == ARDUINO_EVENT_ETH_STOP) g_ethUp = false;
}
#endif
constexpr uint32_t kRetryEveryMs = 60000;  // in access-point fallback, look for the Wi-Fi again
constexpr uint32_t kRetryForMs = 15000;
uint32_t g_lastRetryMs = 0;
bool g_retrying = false;
}  // namespace

void Net::begin(const NodeConfig &cfg) {
  cfg_ = cfg;
  startMs_ = millis();
  WiFi.persistent(false);  // our own settings store holds the credentials
  WiFi.setHostname(cfg_.name.c_str());
#ifdef AETHER_ETH
  WiFi.onEvent(onEthEvent);
  // WT32-ETH01: LAN8720 at PHY address 1, power on GPIO16, MDC 23, MDIO 18, clock in on GPIO0
  ETH.begin(1, 16, 23, 18, ETH_PHY_LAN8720, ETH_CLOCK_GPIO0_IN);
  ETH.setHostname(cfg_.name.c_str());
#endif
  if (cfg_.forceAp || cfg_.wifiSsid.empty()) {
    startAccessPoint();
  } else {
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.begin(cfg_.wifiSsid.c_str(), cfg_.wifiPass.c_str());
    wifiTried_ = true;
  }
}

void Net::startAccessPoint() {
  if (apOn_) return;
  WiFi.mode(wifiTried_ ? WIFI_AP_STA : WIFI_AP);
  // In a cluster, on its channel: the cluster link shares the radio with the access point
  WiFi.softAP(cfg_.name.c_str(), cfg_.apPass.c_str(), cfg_.clusterName.empty() ? 1 : cfg_.clusterChannel);
  dns_.start(53, "*", WiFi.softAPIP());
  apOn_ = true;
  if (wifiTried_) {
    // Scanning for a missing network makes the access point hop channels, so retry now and then
    // instead of all the time
    WiFi.setAutoReconnect(false);
    WiFi.disconnect();
    g_lastRetryMs = millis();
    g_retrying = false;
  }
}

void Net::loop() {
  const uint32_t now = millis();
  const bool staUp = WiFi.status() == WL_CONNECTED;
#ifdef AETHER_ETH
  const bool ethUp = g_ethUp;
#else
  const bool ethUp = false;
#endif

  Mode m = ethUp ? Mode::Ethernet : staUp ? Mode::Wifi : apOn_ ? Mode::AccessPoint : Mode::Connecting;

  // Joined the Wi-Fi after falling back: the access point isn't needed any more
  if (staUp && apOn_ && !cfg_.forceAp) {
    dns_.stop();
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    apOn_ = false;
    g_retrying = false;
    m = ethUp ? Mode::Ethernet : Mode::Wifi;
  }

  if (m == Mode::Connecting && !apOn_ && now - startMs_ >= cfg_.apFallbackS * 1000UL) startAccessPoint();

  if (apOn_ && wifiTried_ && !staUp) {
    if (!g_retrying && now - g_lastRetryMs >= kRetryEveryMs && WiFi.softAPgetStationNum() == 0) {
      WiFi.begin(cfg_.wifiSsid.c_str(), cfg_.wifiPass.c_str());
      g_retrying = true;
      g_lastRetryMs = now;
    } else if (g_retrying && now - g_lastRetryMs >= kRetryForMs) {
      WiFi.disconnect();
      g_retrying = false;
      g_lastRetryMs = now;
    }
  }
  if (!staUp && mode_ == Mode::Wifi) startMs_ = now;  // lost the Wi-Fi: the fallback timer starts again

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
