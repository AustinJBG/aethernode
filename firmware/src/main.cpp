// AetherNode firmware: sACN / Art-Net in over Wi-Fi or Ethernet, BR Mesh lights out over Bluetooth.
// Runs on its own: settings live on the board, the BOOT button starts pairing, and a setup page is
// served at http://<name>.local (or 192.168.4.1 on the node's own access point). The USB console
// stays available for testing. Logic lives in lib/aether_core; this file wires up the hardware.
#include <Arduino.h>
#include <WiFi.h>
#include <esp_mac.h>
#include <esp_task_wdt.h>
#include <mbedtls/md.h>
#include <sys/time.h>
#include <time.h>

#include <cstring>
#include <memory>
#include <new>
#include <string>

#include "board.h"
#include "aether/access.h"
#include "aether/battery_poll.h"
#include "aether/brmesh_driver.h"
#include "aether/button.h"
#include "aether/capacity.h"
#include "aether/config.h"
#include "aether/console.h"
#include "aether/node_core.h"
#include "aether/pairing.h"
#include "aether/net_policy.h"
#include "aether/peers.h"
#include "aether/playback.h"
#include "aether/sacn.h"
#include "aether/sidus.h"
#include "aether/throughput_test.h"
#include "aether/version.h"
#include "aether_local_config.gen.h"  // generated from config/lights.local.json (git-ignored)
#include "cluster_link.h"
#include "aether/loop_stage.h"
#include "diag.h"
#include "esp32_advertiser.h"
#include "esp32_scanner.h"
#include "kept_show.h"
#include "sidus_mesh.h"
#include "udp_in.h"
#include "usb_link.h"
#include "aether/usb_frame.h"
#include "net.h"
#include "ota_guard.h"
#include "aether/ota_trial.h"
#include "settings_store.h"
#include "show_store.h"
#include "web.h"
#include "wifi_trial.h"

using namespace aether;

#ifndef AETHER_STATUS_LED
#define AETHER_STATUS_LED 2  // DevKit blue LED (the red one is power). -1 = none
#endif
#ifndef AETHER_BUTTON_PIN
#define AETHER_BUTTON_PIN 0  // BOOT. -1 = no button (WT32-ETH01: GPIO0 is the Ethernet clock)
#endif
static constexpr uint32_t kPairingModeMs = 5 * 60 * 1000;  // pairing mode turns itself off

static Esp32Advertiser g_adv;
static Esp32Clock g_clock;
static SerialSink g_log;
static BrMeshDriver g_driver(g_adv, g_clock);
static ThroughputTest g_test(g_driver, g_clock, g_log);
static Esp32Scanner g_scanner;
static Pairing g_pairing(g_driver, g_scanner, g_clock, g_log);
static uint32_t hwRandom() { return esp_random(); }
static Console g_console(g_driver, g_test, g_pairing, g_log, g_adv, hwRandom);

static NodeConfig g_cfg;
static SettingsStore g_store;
// Aputure lights go to the Sidus driver, the rest to BR Mesh; the two take turns on the radio
static SidusDriver g_sidus(g_adv, g_clock, sidus_mesh::encoder());
static RoutingDriver g_router(g_driver, g_sidus);
static NodeCore g_node(g_router, g_clock);
static Show g_show;
static ShowStore g_showStore;
static Playback g_playback(g_clock, g_node.merger(), g_node.patch(), g_show);
static Net g_net;
static bool g_bleUp = false;  // the Bluetooth advertiser started (setup)
static Web g_web;
static ButtonGesture g_button;
static UdpIn g_sacnUdp, g_artUdp, g_oscUdp, g_peerUdp;
static bool g_peerOpen = false;  // heartbeats from the other nodes
static peers::Table g_peers;
static bool g_sacnOpen = false, g_artOpen = false, g_oscOpen = false;  // reading a closed socket floods the log
static uint32_t g_netGen = 0;
// The time zone and server the clock was last started with, compared in place: building
// tz + "|" + ntp every pass was two heap blocks a loop on a fragmented heap (O-16)
static std::string g_ntpTz, g_ntpServer;
static bool g_ntpStale = true;  // a new network: start NTP again
static uint32_t g_configVersion = 1;
static uint32_t g_showVersion = 1;  // see WebContext::showVersion

static bool g_pairingMode = false;
static uint32_t g_pairingUntil = 0;
static uint32_t g_locateUntil = 0;  // Locate: the status LED on solid until then (0 = off)
static size_t g_pairedSeen = 0;  // pairing_.pairedIds() already copied into the settings

static std::string g_line;
// A frame line from scripts/usb-page.py (the page over the USB cable): collected apart from what's
// typed, and not echoed
static std::string g_frame;
static bool g_inFrame = false;
// Adopted over ESP-NOW: the settings to store, then restart onto the network
// The settings an adoption hands over, until they are put in place (only made when a node is adopted:
// a whole second copy of the settings used to be held for good, 0.32.0)
static std::unique_ptr<NodeConfig> g_adoptedCfg;
static bool g_adoptedJoin = false;
static uint32_t g_adoptedAt = 0;
static uint32_t g_lastAsyncErrors = 0;

// ---- settings -------------------------------------------------------------------------------

static void configChanged() {
  std::vector<SidusLight> aputure;
  for (const FixtureConfig &f : g_cfg.fixtures)
    if (f.aputure) aputure.push_back(SidusLight{f.lightId, f.meshAddr, f.kelvin, f.whiteRgb, f.sidusRgb});
  g_sidus.configure(aputure);
  sidus_mesh::setKeys(g_cfg);
  cluster_link::reconfigure();  // name, priority, cluster fields
  g_net.settingsChanged();      // the cluster's access-point password
  g_node.applyConfig(g_cfg);
  g_pairing.setUsedIds(lightIds(g_cfg));
  {
    // bulbs already paired as lights: heard again (after any power-up), they're left alone
    std::vector<std::pair<std::string, uint8_t>> known;
    for (const FixtureConfig &f : g_cfg.fixtures)
      if (!f.aputure && !f.bulb.empty()) known.emplace_back(f.bulb, f.lightId);
    g_pairing.setKnownBulbs(known);
  }
  g_pairing.tunables().group = g_cfg.pairGroup;
  g_console.setLightIds(lightIds(g_cfg));
  if (g_cfg.hasMeshKey) g_driver.setMeshKey(g_cfg.meshKey);
  g_driver.tunables().advDurationMs = g_cfg.sendMs;
  // Advertise every 20 ms (the least BLE allows) so each command gets 2-3 tries in its burst, and
  // resend settled values: both make up for the commands a bulb misses.
  g_driver.tunables().advIntervalMin = 0x20;
  g_driver.tunables().advIntervalMax = 0x20;
  g_driver.tunables().refresh1Ms = 120;
  g_driver.tunables().refresh2Ms = 1000;
  g_driver.tunables().refresh3Ms = 3000;  // 4 s after the value: a missed one isn't left for the 12 s keep-alive
  // Idle, every value again now and then: a light switched off and on mid-look comes back to it
  // (A-107, O-19)
  g_driver.tunables().keepAliveMs = 12000;
  // A cue or fader across many bulbs: short first sends with short gaps while 4 or more wait,
  // refresh1 repairs a miss (O-10; set on the Output page since 0.29.0)
  g_driver.tunables().busyDurMs = g_cfg.bulbBusyMs;
  g_driver.tunables().busyGapMs = g_cfg.bulbGapMs;
  // One packet for every bulb when they share a value (0.35.0, off unless set)
  g_driver.tunables().groupSend = g_cfg.bulbGroupSend;
  g_driver.tunables().groupKind = g_cfg.bulbGroupKind;
  g_driver.tunables().groupAddr = g_cfg.bulbGroupAddr;
  g_sidus.tunables().keepAliveMs = 15000;
  for (const FixtureConfig &f : g_cfg.fixtures)
    g_driver.setWhiteSource(f.lightId, f.whiteRgb ? WhiteSource::Rgb : WhiteSource::Auto,
                            RgbWhite{f.rgbWhite[0], f.rgbWhite[1], f.rgbWhite[2]});
  // Clock: the time zone applies at once; NTP (re)starts once the network is up (see loop)
  setenv("TZ", g_cfg.tz.c_str(), 1);
  tzset();
  g_store.markDirty(millis());
  g_configVersion++;
}

// Starts or restarts NTP when the network is up and the server or time zone changed
static void clockLoop(uint32_t now) {
  if (g_netGen && (g_ntpStale || g_ntpTz != g_cfg.tz || g_ntpServer != g_cfg.ntp)) {
    g_ntpStale = false;
    g_ntpTz = g_cfg.tz;
    g_ntpServer = g_cfg.ntp;
    configTzTime(g_cfg.tz.c_str(), g_cfg.ntp.c_str());
  }
  static uint32_t at = 0;
  if (now - at < 1000) return;
  at = now;
  time_t t = time(nullptr);
  if (t < 1700000000) {
    // Not set yet. In a cluster, a member that has a clock lends it (A-76: on a show network with
    // no internet, or a leader taking over before NTP answered, the schedule never ran). The page
    // can set it too (POST /api/time).
    const uint32_t c = g_peers.clusterClock(now);
    if (!c) return;
    struct timeval tv = {static_cast<time_t>(c), 0};
    settimeofday(&tv, nullptr);
    g_log.printf("Clock set from the cluster\n");
    t = static_cast<time_t>(c);
  }
  struct tm lt;
  localtime_r(&t, &lt);
  // In a cluster the leader runs the schedule (the others would run it again)
  const char *role = cluster_link::role();
  if (role[0] && strcmp(role, "leader") != 0) {
    g_playback.scheduleSeen(scheduleDay(lt.tm_year, lt.tm_yday), lt.tm_hour * 60 + lt.tm_min);  // (T-10)
    return;
  }
  const int ran = g_playback.runSchedule(scheduleDay(lt.tm_year, lt.tm_yday), lt.tm_wday, lt.tm_hour * 60 + lt.tm_min);
  if (ran) g_log.printf("Schedule %02d:%02d: %d event%s\n", lt.tm_hour, lt.tm_min, ran, ran == 1 ? "" : "s");
}

static void loadSettings() {
  bool corrupt = false;
  const bool loaded = g_store.load(g_cfg, corrupt);
  bool save = false;
  if (!loaded) {
    // First boot (or unreadable settings): defaults, named after the board
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    char name[24];
    snprintf(name, sizeof(name), "aethernode-%02x%02x", mac[4], mac[5]);
    g_cfg = NodeConfig();
    g_cfg.name = name;
    if (corrupt) {
      // Defaults for this run only. The stored settings stay as they are until someone chooses
      // new ones (SettingsStore::acceptLoss): another firmware version may well read them.
      g_cfg.forceAp = true;
      g_log.write("WARN stored settings are unreadable: running on defaults with the access point, and keeping them\n");
    } else {
      save = true;  // (the access-point password is the default: access::kDefaultApPass)
      static const uint8_t ids[] = AETHER_LIGHT_IDS;
      for (uint8_t id : ids)
        if (id) addLight(g_cfg, id);
    }
  }
#if AETHER_HAS_MESH_KEY
  // A key in config/lights.local.json seeds a board that doesn't have one yet
  if (!g_cfg.hasMeshKey) {
    static const uint8_t key[4] = AETHER_MESH_KEY_BYTES;
    memcpy(g_cfg.meshKey, key, 4);
    g_cfg.hasMeshKey = true;
    save = true;
    g_log.write("Mesh key: copied from config/lights.local.json into the board's settings\n");
  }
#endif
  if (g_cfg.apiToken.empty()) {  // for Companion; shown on the control page
    char t[17];
    snprintf(t, sizeof(t), "%08lx%08lx", (unsigned long)esp_random(), (unsigned long)esp_random());
    g_cfg.apiToken = t;
    save = true;
  }
  if (save && !corrupt) g_store.saveNow(g_cfg);
}

// The console's 'key' and 'newkey' set the driver's key: keep the stored settings in step
static void syncKeyFromConsole() {
  if (!g_driver.hasMeshKey()) return;
  const uint8_t *k = g_driver.encoder().meshKey();
  if (g_cfg.hasMeshKey && memcmp(k, g_cfg.meshKey, 4) == 0) return;
  memcpy(g_cfg.meshKey, k, 4);
  g_cfg.hasMeshKey = true;
  g_store.saveNow(g_cfg);
  g_configVersion++;
  g_log.write("Mesh key saved to the board's settings\n");
}

// The memory free now, for the limits on the settings and show (aether/capacity.h)
static capacity::Memory memoryNow() { return capacity::Memory{ESP.getFreeHeap(), diag::largestBlock()}; }
// In a cluster every member takes the settings and the show in as one version
static size_t showHeldWithSettings() { return g_cfg.clusterName.empty() ? 0 : capacity::showBytes(g_show); }
static bool showMayGrow(size_t was, size_t now, std::string &why) {
  const size_t also = g_cfg.clusterName.empty() ? 0 : capacity::settingsBytes(g_cfg);
  return capacity::mayGrow("show", was, now, capacity::kShowMax, memoryNow(), why, also);
}
// Room for one more light: why not, or nullptr (0.32.0: asked before pairing starts, so a light is
// never paired that the node then can't keep)
static const char *noRoomForLight() {
  static std::string why;
  if (!freeLightId(g_cfg) || !nextFreeAddress(g_cfg)) return "no room for another light: every light ID or DMX address is taken";
  if (!capacity::roomForLight(g_cfg, memoryNow(), why, showHeldWithSettings())) return why.c_str();
  return nullptr;
}

static const char *setPairingMode(bool on);

// Newly paired bulbs become lights at the next free DMX address
static void syncPairedLights() {
  const std::vector<uint8_t> &paired = g_pairing.pairedIds();
  bool changed = false;
  for (; g_pairedSeen < paired.size(); g_pairedSeen++) {
    const uint8_t id = paired[g_pairedSeen];
    bool known = false;
    for (const FixtureConfig &f : g_cfg.fixtures) known = known || f.lightId == id;
    if (!known) {
      if (const char *why = noRoomForLight()) {
        g_log.printf("WARN light %u paired but not kept: %s\n", id, why);
        if (g_pairingMode) setPairingMode(false);  // (no more of them)
        continue;
      }
    }
    if (addLight(g_cfg, id)) {
      for (FixtureConfig &f : g_cfg.fixtures)
        if (f.lightId == id) {
          {
            // its code, or the longer one with its device ID for a light paired again (0.38.0)
            const std::string code = g_pairing.bulbCode(id);
            if (f.bulb.empty() || (f.bulb.size() == 12 && code.size() == 24 && code.compare(0, 12, f.bulb) == 0))
              f.bulb = code;
          }
          // In a cluster, this node sends to it: it was in reach to pair (A-66: it was left to the
          // leader, wherever that was)
          if (!g_cfg.clusterName.empty() && !f.sentBy) f.sentBy = cluster_link::selfId();
          g_log.printf("LIGHT %u added at DMX %u-%u, universe %u\n", id,
                       f.address, f.address + footprint(f.personality) - 1, g_cfg.universe);
        }
      changed = true;
    } else {
      g_log.printf("WARN light %u paired but the universe is full: not patched\n", id);
    }
  }
  if (changed) configChanged();
}

// ---- the radio --------------------------------------------------------------------------------

// A-108: a controller that has stopped answering refuses every advertisement, each after its
// timeouts; the driver backs off, and after diag::kRadioStuckMs of nothing but timeouts the node
// restarts (nothing else brings it back). Not while an upload holds the radio (paused).
static uint32_t g_radioRefusedSince = 0;
static void radioWatch(uint32_t now) {
  const bool refusing = g_bleUp && g_driver.failingForMs() > 0 && !Esp32Advertiser::paused &&
                        (Esp32Advertiser::lastError & 0xFFFF) >= 0x100;
  if (!refusing) {
    g_radioRefusedSince = 0;
  } else if (!g_radioRefusedSince) {
    g_radioRefusedSince = now ? now : 1;
    g_log.printf("WARN Bluetooth refuses to advertise (error %08lx): the node restarts if it goes on\n",
                 (unsigned long)Esp32Advertiser::lastError);
  } else if (now - g_radioRefusedSince >= diag::kRadioStuckMs) {
    if (g_store.dirty()) g_store.saveNow(g_cfg);
    if (g_showStore.dirty()) g_showStore.saveNow(g_show);
    diag::radioStuck((now - g_radioRefusedSince) / 1000, Esp32Advertiser::lastError);
  }
}

// A-81: an Aputure job's scan replaces the bulbs' and ends it, so pairing mode heard nothing more.
// Runs in the Sidus task as it gives the radio back (hci::command is locked).
static void sidusAirBack() {
  if (g_scanner.scanning()) g_scanner.start();
}

static void startSidus() {
  sidus_mesh::onAirBack(sidusAirBack);
  sidus_mesh::begin(g_adv);
}

// Bluetooth that didn't start at boot is tried again every 5 s for a minute (it was only logged,
// and no light got anything until someone restarted the node)
static void bluetoothRetry(uint32_t now) {
  static uint32_t lastTry = 0;
  static uint8_t tries = 0;
  if (g_bleUp || tries >= 12 || now - lastTry < 5000) return;
  lastTry = now;
  tries++;
  if (!g_driver.begin()) {
    g_log.printf("Bluetooth: still not started (try %u of 12)\n", tries);
    return;
  }
  g_bleUp = true;
  startSidus();
  configChanged();  // the Aputure keys and lights, now there's a radio for them
  g_log.write("Bluetooth: started on a later try\n");
}

// ---- pairing mode (BOOT press or setup page) ------------------------------------------------

// Returns why it couldn't start, or nullptr
static const char *setPairingMode(bool on) {
  if (on && !g_driver.hasMeshKey()) {
    g_log.write("ERR pairing mode needs a mesh key ('newkey' on the console)\n");
    return "no mesh key on this node yet";
  }
  if (on) {
    if (const char *why = noRoomForLight()) {
      g_log.printf("ERR pairing mode: %s\n", why);
      return why;
    }
  }
  if (on && sidus_mesh::busy()) {  // A-81: its job has the radio's scan, and ending would stop ours
    g_log.write("ERR pairing mode: an Aputure job has the radio, try again in a moment\n");
    return "an Aputure light is being paired or read: try again in a moment";
  }
  if (on) {
    // A-149: a scan the radio refused used to show pairing mode for 5 minutes, hearing nothing
    if (!g_pairing.startScan() && !g_pairing.startScan()) {
      g_log.printf("ERR pairing mode: the radio wouldn't listen (scan status %d)\n", g_scanner.startStatus());
      g_pairingMode = false;
      g_pairing.setAutoPair(false);
      return "the radio wouldn't start listening for bulbs";
    }
    g_pairingMode = true;
    g_pairing.setAutoPair(true);
    g_pairingUntil = millis() + kPairingModeMs;
    g_log.write("PAIRING MODE on for 5 minutes: power on the new bulbs\n");
  } else {
    g_pairingMode = false;
    g_pairing.setAutoPair(false);
    g_pairing.stopScan();
    g_log.write("PAIRING MODE off\n");
  }
  return nullptr;
}

static uint32_t pairingSecondsLeft() {
  // (read in the pass where the 5 minutes ran out, the difference used to wrap to 4,294,967 s)
  if (!g_pairingMode) return 0;
  const int32_t left = static_cast<int32_t>(g_pairingUntil - millis());
  return left > 0 ? static_cast<uint32_t>(left + 999) / 1000 : 0;
}

// ---- network --------------------------------------------------------------------------------

static void restartUdp() {
  g_sacnUdp.stop();
  g_artUdp.stop();
  g_oscUdp.stop();
  g_peerUdp.stop();
  g_sacnOpen = g_artOpen = g_oscOpen = g_peerOpen = false;
  if (!g_net.up()) return;
  g_peerOpen = g_peerUdp.begin(peers::kPort);
  if (g_cfg.sacn) {
    if (g_cfg.multicast && g_net.mode() == Net::Mode::Ethernet) {
      uint8_t g[4];
      sacn::multicastAddress(g_cfg.universe, g);
      g_sacnOpen = g_sacnUdp.beginMulticast(IPAddress(g[0], g[1], g[2], g[3]), sacn::kPort);  // + unicast
    } else {
      g_sacnOpen = g_sacnUdp.begin(sacn::kPort);
    }
  }
  if (g_cfg.artnet) g_artOpen = g_artUdp.begin(artnet::kPort);
  if (g_cfg.osc) {
    g_oscOpen = g_oscUdp.begin(g_cfg.oscPort);
    if (!g_oscOpen) g_log.printf("WARN couldn't open OSC port %u\n", g_cfg.oscPort);
  }
  if (g_cfg.sacn && !g_sacnOpen) g_log.write("WARN couldn't open the sACN port\n");
  if (g_cfg.artnet && !g_artOpen) g_log.write("WARN couldn't open the Art-Net port\n");

  const IPAddress ip = g_net.ip();
  const uint8_t ipb[4] = {ip[0], ip[1], ip[2], ip[3]};
  uint8_t mac[6];
  g_net.mac(mac);
  g_node.setNetInfo(ipb, mac, g_net.dhcp(), g_cfg.name.c_str());
}

static void printNet() {
  g_log.printf("NET %s ip=%s name=%s.local", g_net.modeName(), g_net.ip().toString().c_str(), g_cfg.name.c_str());
  if (g_net.mode() == Net::Mode::Wifi) g_log.printf(" ssid=%s rssi=%d", g_net.ssid().c_str(), g_net.rssi());
  if (g_net.apOn()) g_log.printf(" access-point=%s", g_cfg.name.c_str());
  g_log.printf(" universe=%u lights=%u\n", g_cfg.universe, (unsigned)g_cfg.fixtures.size());
}

// sACN's longest packet is 638 bytes and Art-Net's 530: one that fills the buffer was longer
// One receive buffer for every UDP input: sACN, Art-Net, OSC and the other nodes' heartbeats are read
// one after another in the loop, and each packet is dealt with before the next read (there were
// three buffers, 1.7 KB held for good, 0.32.0)
static uint8_t g_rx[700];
static void pollUdp(UdpIn &u, uint16_t port) {
  static uint8_t reply[artnet::kPollReplySize];
  g_node.pollUdp(u, port, g_rx, sizeof(g_rx), reply, sizeof(reply));
}

// ---- status LED -----------------------------------------------------------------------------
//   short blink every 2 s   network up, idle         double blink every 2 s   own access point
//   slow 1 Hz blink         joining the network      mostly on                receiving sACN/Art-Net
//   steady 2 Hz blink       pairing mode             fast flicker             sending pairing packets
//   quick flash             a command went to a light
//   held BOOT: on after 3 s (release = access point), fast flicker at 10 s (network reset)
//   on solid, no flicker      Locate (from the page)

static void updateLed() {
  static uint32_t lastSends = 0, flashUntil = 0;
  const uint32_t now = millis();
  const uint32_t sends = g_driver.status().sends;
  if (sends != lastSends) {
    lastSends = sends;
    flashUntil = now + 40;  // (compared as a difference: A-134, it stuck inverted at the wrap)
  }
  bool provisioning = false;
  for (const SeenBulb &b : g_pairing.bulbs()) provisioning = provisioning || b.pairing;

  const uint32_t held = g_button.heldMs(now);
  bool on;
  bool flashable = true;
  if (held >= ButtonGesture::kResetHoldMs) on = (now / 50) % 2, flashable = false;
  else if (held >= ButtonGesture::kApHoldMs) on = true, flashable = false;
  else if (g_locateUntil && static_cast<int32_t>(g_locateUntil - now) > 0) on = true, flashable = false;
  else if (provisioning) on = (now / 62) % 2, flashable = false;
  else if (g_pairing.scanning()) on = (now / 250) % 2;
  else if (g_node.receiving()) on = true;
  else if (g_net.mode() == Net::Mode::Connecting) on = (now / 500) % 2;
  else if (g_net.mode() == Net::Mode::AccessPoint) {
    const uint32_t t = now % 2000;
    on = t < 60 || (t >= 200 && t < 260);
  } else on = (now % 2000) < 60;
  if (flashable && static_cast<int32_t>(flashUntil - now) > 0) on = !on;
  if (AETHER_STATUS_LED >= 0) digitalWrite(AETHER_STATUS_LED, on ? HIGH : LOW);
}

// ---- console extras (node-level commands the core console doesn't know) --------------------

// Why this node has to move to another Sidus address at the next check (the cluster says ours is
// another member's, or it was asked for on the console), or null
static const char *g_sidusMoveWhy = nullptr;

static bool nodeCommand(const std::string &line) {
  if (line == "net") return printNet(), true;
  if (line == "pairmode on") return setPairingMode(true), true;
  if (line == "pairmode off") return setPairingMode(false), true;
  if (line.rfind("go ", 0) == 0) {  // go <scene>
    const long id = strtol(line.c_str() + 3, nullptr, 10);
    g_log.write(g_playback.goScene(static_cast<uint16_t>(id)) ? "OK\n" : "ERR no such scene\n");
    return true;
  }
  if (line == "cue go") return g_log.write(g_playback.cueGo() ? "OK\n" : "ERR no next cue\n"), true;
  if (line == "cue back") return g_log.write(g_playback.cueBack() ? "OK\n" : "ERR no previous cue\n"), true;
  if (line == "release") {
    g_node.effects().stopAll();  // (as the page's Clear all)
    g_playback.release();
    g_node.releaseParks();
    g_log.write("OK released to the network\n");
    return true;
  }
  if (line == "aputure newaddr") {  // a test: do the Aputure lights follow this node to a new address?
    if (!g_cfg.hasSidusKeys) return g_log.write("ERR no Aputure light has been paired\n"), true;
    g_sidusMoveWhy = "asked for on the console";
    g_log.write("OK moving within a second\n");
    return true;
  }
  if (line == "config") {
    g_log.printf("%s\n", configToJson(g_cfg, false).c_str());
    return true;
  }
  if (line.rfind("wifi ", 0) == 0) {  // wifi <ssid> [password]  (no spaces in the name)
    const size_t sp = line.find(' ', 5);
    NodeConfig next = g_cfg;
    next.wifiSsid = line.substr(5, sp == std::string::npos ? std::string::npos : sp - 5);
    next.wifiPass = sp == std::string::npos ? "" : line.substr(sp + 1);
    next.forceAp = false;
    std::string err;
    if (!validateConfig(next, err)) return g_log.printf("ERR %s\n", err.c_str()), true;
    g_cfg = next;
    g_store.acceptLoss();
    g_store.saveNow(g_cfg);
    g_log.write("OK Wi-Fi saved, restarting\n");
    delay(300);
    ESP.restart();
  }
  return false;
}

// ---- setup and loop -------------------------------------------------------------------------

// ---- Aputure lights ----------------------------------------------------------------------------

// Moves this node to a Sidus address nothing has sent from, where the sequence count starts again
// (see sidus.h sidusSeqSpent and sidus_mesh::addressSpent). The old one is never taken again.
static void takeFreshSidusAddr(const char *why) {
  std::vector<uint16_t> inUse;
  if (!g_cfg.clusterName.empty())
    for (const cluster::Member &m : cluster_link::core().members()) inUse.push_back(m.sidusAddr);
  sidus_mesh::sentFrom(inUse);  // and whatever this board has sent from before, whatever the settings say
  const uint16_t a = freshSidusAddr(g_cfg, inUse);
  static bool said = false;
  if (!a) {
    if (!said) g_log.printf("WARN no Sidus address is left for this node (%s): Aputure lights may ignore it\n", why);
    said = true;
    return;
  }
  g_log.printf("Aputure: this node now sends from Sidus address %u (was %u): %s\n", a, g_cfg.sidusAddr, why);
  useSidusAddr(g_cfg, g_cfg.sidusAddr);
  g_cfg.sidusAddr = a;
  useSidusAddr(g_cfg, a);
  sidus_mesh::startAddress(g_cfg, true);
  configChanged();
  g_store.saveNow(g_cfg);
}

// Starts pairing the next Aputure light; returns what's wrong, or "" once it's started
static std::string startAputurePairing() {
  if (const char *why = noRoomForLight()) return why;
  if (!g_cfg.hasSidusKeys) {  // the node's own Sidus network, made once
    esp_fill_random(g_cfg.sidusNetKey, 16);
    esp_fill_random(g_cfg.sidusAppKey, 16);
    g_cfg.sidusIv = 0;
    g_cfg.hasSidusKeys = true;
    sidus_mesh::startAddress(g_cfg, false);  // keys made here: this address and its count are this node's
    configChanged();
    g_store.saveNow(g_cfg);
  }
  const uint16_t addr = nextSidusAddress(g_cfg);
  if (!addr) return "the Sidus mesh is full";
  if (!sidus_mesh::startPairing(addr)) return "already pairing or resetting a light";
  return "";
}

// A light that finished pairing joins the settings
static void aputurePaired() {
  sidus_mesh::Paired p;
  if (!sidus_mesh::takePaired(p)) return;
  const uint8_t id = addAputureLight(g_cfg, p.addr, p.elements, p.devKey, p.uuid);
  if (!id) return g_log.write("WARN an Aputure light paired but there was no room to add it\n");
  if (!g_cfg.clusterName.empty())  // in a cluster, this node sends to it: it was in reach to pair (A-66)
    for (FixtureConfig &f : g_cfg.fixtures)
      if (f.lightId == id) f.sentBy = cluster_link::selfId();
  g_log.printf("Aputure light paired as light %u (mesh %04x)\n", id, p.addr);
  configChanged();
  g_store.saveNow(g_cfg);
}

// 0.10.0's test build kept its one light in its own storage: bring it into the settings
static bool importTestLight() {
  sidus_mesh::Paired p;
  uint8_t nk[16], ak[16];
  if (!sidus_mesh::legacyLight(p, nk, ak)) return false;
  if (!g_cfg.hasSidusKeys) {
    memcpy(g_cfg.sidusNetKey, nk, 16);
    memcpy(g_cfg.sidusAppKey, ak, 16);
    g_cfg.sidusIv = 0;
    g_cfg.hasSidusKeys = true;
    sidus_mesh::startAddress(g_cfg, false);  // this board's own, from its test build
  }
  bool added = false;
  if (!memcmp(g_cfg.sidusNetKey, nk, 16) && !memcmp(g_cfg.sidusAppKey, ak, 16)) {
    const uint8_t id = addAputureLight(g_cfg, p.addr, p.elements, p.devKey, p.uuid);
    if (id) g_log.printf("Aputure light from the test build added as light %u\n", id);
    added = id != 0;
  }
  sidus_mesh::clearLegacy();
  return added;
}

// ---- other nodes --------------------------------------------------------------------------------

static const char *const kBoard = AETHER_BOARD_NAME;
// The board this image is for, in the image where an upload can find it (aether/board_marker.h)
extern "C" const char kAetherBoardMarker[] = "AETHER-BOARD:" AETHER_BOARD_NAME ";";

static peers::Info selfInfo() {
  peers::Info i;
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  char b[24];
  snprintf(b, sizeof(b), "aethernode-%02x%02x", mac[4], mac[5]);
  i.id = b;
  i.name = g_cfg.name;
  i.ip = g_net.ip().toString().c_str();
  i.fw = AETHER_FW_LABEL;
  i.board = kBoard;
  i.mode = g_net.modeName();
  i.rssi = g_net.mode() == Net::Mode::Wifi ? g_net.rssi() : 0;
  i.uptimeS = diag::uptimeS();
  i.lights = static_cast<uint16_t>(g_cfg.fixtures.size());
  i.trial = ota_guard::onTrial();
  i.cluster = g_cfg.clusterName;
  i.heapKB = static_cast<uint16_t>(ESP.getFreeHeap() / 1024);
  i.heapMinKB = static_cast<uint16_t>(ESP.getMinFreeHeap() / 1024);
  i.restart = diag::restart();
  i.crashes = static_cast<uint16_t>(diag::crashCount());
  const time_t now = time(nullptr);
  if (now >= static_cast<time_t>(peers::kClockValidS)) i.clockS = static_cast<uint32_t>(now);
  return i;
}

// A heartbeat's signature in a cluster (peers.h): HMAC-SHA256 with the cluster key, the first 8 bytes
static void heartbeatMac(const char *text, size_t n, uint8_t out[8]) {
  static const char kDomain[] = "aethernode heartbeat\n";  // (the key also seals the cluster link: kept apart)
  uint8_t full[32] = {0};
  mbedtls_md_context_t c;
  mbedtls_md_init(&c);
  if (mbedtls_md_setup(&c, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1) == 0 &&
      mbedtls_md_hmac_starts(&c, g_cfg.clusterKey, sizeof(g_cfg.clusterKey)) == 0) {
    mbedtls_md_hmac_update(&c, reinterpret_cast<const uint8_t *>(kDomain), sizeof(kDomain) - 1);
    mbedtls_md_hmac_update(&c, reinterpret_cast<const uint8_t *>(text), n);
    mbedtls_md_hmac_finish(&c, full);
  }
  mbedtls_md_free(&c);
  memcpy(out, full, 8);
}

// Says we're here every few seconds, and listens for the others
static void peersLoop(uint32_t now) {
  if (!g_peerOpen) return;
  static uint32_t lastBeat = 0;
  static std::string selfId;
  if (selfId.empty()) selfId = selfInfo().id;
  if (now - lastBeat >= peers::kIntervalMs || !lastBeat) {
    lastBeat = now ? now : 1;
    g_peers.setCluster(g_cfg.clusterName, heartbeatMac);
    const std::string hb = peers::heartbeat(selfInfo(), g_cfg.clusterName.empty() ? peers::Mac() : peers::Mac(heartbeatMac));
    // The heartbeat is also the check that the node can still send: if none has gone out for a
    // minute while it's on the Wi-Fi or the cable, it can't recover by itself (see diag::netStuck)
    static net_policy::SendWatch watch;
    const bool sent = g_peerUdp.send(IPAddress(255, 255, 255, 255), peers::kPort, reinterpret_cast<const uint8_t *>(hb.data()), hb.size());
    const bool linkUp = (g_net.mode() == Net::Mode::Wifi && WiFi.status() == WL_CONNECTED) ||
                        (g_net.mode() == Net::Mode::Ethernet && g_net.ethUp());
    if (const uint32_t ms = watch.beat(now, sent, linkUp)) diag::netStuck(ms / 1000);
    g_peers.expire(now);
  }
  char *const buf = reinterpret_cast<char *>(g_rx);  // (512 bytes of it, as before)
  for (int k = 0; k < 4; k++) {
    IPAddress from;
    const int len = g_peerUdp.read(g_rx, 512, from);
    if (len <= 0) break;
    g_peers.onPacket(buf, static_cast<size_t>(len), from.toString().c_str(), now, selfId);
  }
}

void setup() {
  // Room for the page over the USB cable (usb_link): its frames are written whole, never waited
  // on, and a burst from the laptop isn't lost while the loop is busy with the radio
  Serial.setTxBufferSize(1024);
  Serial.setRxBufferSize(1024);
  Serial.begin(115200);
  ota_guard::onBoot();  // first: after a failed update, back to the previous firmware (before anything that could crash)
  diag::begin();        // why it restarted; after a crash, what happened
  if (AETHER_STATUS_LED >= 0) pinMode(AETHER_STATUS_LED, OUTPUT);
  if (AETHER_BUTTON_PIN >= 0) pinMode(AETHER_BUTTON_PIN, INPUT_PULLUP);
  delay(200);
  g_log.printf("\nAetherNode %s, restarted: %s (reset reason %d)\n", AETHER_FW_LABEL, diag::restart(), diag::resetCode());
  g_log.printf("Built for %s\n", kAetherBoardMarker + 13);  // (and so the marker stays in the image)
  if (diag::crashed()) g_log.printf("WARN %s\n", diag::lastCrash().c_str());

  const bool ok = g_driver.begin();
  g_bleUp = ok;
  if (ok) startSidus();
  g_log.printf("BLE advertiser: %s, free memory %u KB\n", ok ? "up" : "FAILED", (unsigned)(ESP.getFreeHeap() / 1024));

  loadSettings();
  wifi_trial::onBoot();
  if (wifi_trial::state() == wifi_trial::State::Trying)
    g_log.printf("Wi-Fi: trying %s; back to the old network if it isn't joined in %lu s\n", wifi_trial::ssid().c_str(),
                 (unsigned long)(wifi_trial::kTryMs / 1000));
  if (g_cfg.hasMeshKey) g_driver.setMeshKey(g_cfg.meshKey);
  g_log.printf("Mesh key: %s\n", g_cfg.hasMeshKey ? "set" : "MISSING (type 'newkey' to make one)");
  if (!g_cfg.clusterName.empty())  // a member's access point is the cluster's, with the cluster's password
    g_log.printf("Access point: %s, password: %s\n", Net::clusterApSsid(g_cfg).c_str(), Net::clusterApPass(g_cfg).c_str());
  else
    g_log.printf("Access point: %s, password: %s\n", g_cfg.name.c_str(), g_cfg.apPass.c_str());
  const bool imported = ok && importTestLight();
  configChanged();
  g_store.markClean();  // loading isn't a change
  if (imported) g_store.saveNow(g_cfg);
  g_pairedSeen = g_pairing.pairedIds().size();

  // Show (scenes, cues); the power-up scene gives a known look until a console sends
  if (!g_showStore.begin()) g_log.write("WARN show storage didn't mount: scenes won't be saved\n");
  if (g_showStore.load(g_show))
    g_log.printf("Show: %u scenes, %u cues\n", (unsigned)g_show.scenes.size(), (unsigned)cueCount(g_show));
  else if (g_showStore.unreadable())
    g_log.printf("WARN the stored show is unreadable (%s): it's kept where it is and this node starts with an empty one\n",
                 g_showStore.loadError().c_str());
  // After a crash, a watchdog or a software restart a stand-alone node carries on with the show it
  // had (A-77); the power-up scene is for a power cut
  uint8_t keptMaster = 255;
  bool keptBlackout = false;
  const size_t kept = kept_show::restore(g_playback, g_node, g_cfg, keptMaster, keptBlackout);
  if (kept)
    g_log.printf("Restarted (%s): carrying on with the show it had (%u lights%s)\n", diag::restart(), (unsigned)kept,
                 keptBlackout ? ", blackout" : "");
  else if (g_show.powerUpScene && g_playback.goScene(g_show.powerUpScene))
    g_log.printf("Power-up scene %u\n", g_show.powerUpScene);

  g_net.begin(g_cfg);
  WebContext ctx;
  ctx.cfg = &g_cfg;
  ctx.store = &g_store;
  ctx.node = &g_node;
  g_playback.onFire = [](uint8_t id) { g_node.fire(id); };
  g_playback.onWake = [](uint8_t id) { g_node.wake(id); };
  g_playback.onReleaseAll = [] {  // the schedule's Clear all, as the page's
    g_node.effects().stopAll();
    g_node.releaseParks();
  };
  g_playback.mayGrow = showMayGrow;
  ctx.drv = &g_driver;
  ctx.bluetoothUp = &g_bleUp;  // (read live: a later try can start it)
  ctx.sidus = &g_sidus;
  ctx.pairing = &g_pairing;
  ctx.net = &g_net;
  ctx.playback = &g_playback;
  ctx.show = &g_show;
  ctx.showStore = &g_showStore;
  ctx.configVersion = &g_configVersion;
  g_showVersion = esp_random() | 1;
  ctx.showVersion = &g_showVersion;
  ctx.setPairingMode = setPairingMode;
  ctx.pairingMode = [] { return g_pairingMode; };
  ctx.pairingSecondsLeft = pairingSecondsLeft;
  ctx.updating = [](bool on) {
    // Writing flash: no Bluetooth (bulbs, Sidus) and no cluster frames to handle meanwhile, and
    // the cluster told first so it says "updating" instead of "out of reach"
    if (on) g_adv.stop();
    Esp32Advertiser::paused = on;
    cluster_link::updating(on);
    // Nothing reads the inputs meanwhile, and what arrives piles up in memory until it runs out
    // (the node froze partway through updates): closed now, opened again if the update fails
    if (on) {
      g_sacnUdp.stop(), g_artUdp.stop(), g_oscUdp.stop(), g_peerUdp.stop();
      g_sacnOpen = g_artOpen = g_oscOpen = g_peerOpen = false;
    } else {
      restartUdp();
    }
  };
  ctx.locate = [](uint32_t ms) {
    g_locateUntil = ms ? (millis() + ms) | 1 : 0;
    g_log.printf(ms ? "Locate: status LED on for %u s\n" : "Locate: off\n", (unsigned)(ms / 1000));
  };
  ctx.locateSecondsLeft = []() -> uint32_t {
    if (!g_locateUntil) return 0;
    const int32_t left = static_cast<int32_t>(g_locateUntil - millis());
    if (left <= 0) return g_locateUntil = 0, 0u;
    return static_cast<uint32_t>(left + 999) / 1000;
  };
  ctx.configChanged = configChanged;
  ctx.startAputurePairing = startAputurePairing;
  ctx.peers = &g_peers;
  ctx.selfInfo = selfInfo;
  g_web.begin(ctx);
  if (kept) g_web.setMaster(keptMaster, keptBlackout);
  // (updates: the page reads the feed and uploads the file, web/ota.js. The node's own HTTPS
  // download went in 0.26.0, O-04: it took about 13% of the flash and 40 KB of memory to run)

  // The cluster link (after the Wi-Fi is started: it runs on the same radio)
  cluster_link::Hooks ch;
  ch.cfg = &g_cfg;
  ch.show = &g_show;
  ch.clock = &g_clock;
  ch.log = &g_log;
  // Only the half that changed, and saved with the stores' own batching (O-06): every version
  // used to rebuild the settings and write both files at once, inside the loop, on every node
  ch.applied = [](bool settings, bool show, bool inputs) {
    if (settings) {
      configChanged();
      g_store.markDirty(millis());
    }
    if (show) {
      g_showStore.acceptLoss();  // the cluster's show replaces one this firmware couldn't read
      g_showStore.markDirty(millis());
      if (!++g_showVersion) g_showVersion = 1;  // the cluster's show replaced ours: open pages reload it
    }
    if (inputs) restartUdp();
  };
  ch.saveSettings = [] { g_store.markDirty(millis()); };
  ch.dataSaved = [] { return !g_store.dirty() && !g_showStore.dirty(); };
  ch.changes = [] { return g_store.changes() + g_showStore.changes(); };
  ch.sidusMoved = [] { g_sidusMoveWhy = "another member of the cluster uses the old one"; };
  ch.node = &g_node;
  ch.playback = &g_playback;
  ch.ip = [] {
    const IPAddress a = g_net.ip();
    return a == IPAddress(0, 0, 0, 0) ? 0u
                                      : (uint32_t(a[0]) << 24) | (uint32_t(a[1]) << 16) | (uint32_t(a[2]) << 8) | a[3];
  };
  ch.control = [](const std::string &cmd) { return g_web.runControl(cmd); };
  ch.setMaster = [](uint8_t level, bool blackout) { g_web.setMaster(level, blackout); };
  // Pairing turned on here from another node's page (0.38.0): what it hears and pairs is told back
  ch.setPairing = [](bool on) {
    if (on) g_store.acceptLoss();  // lights paired now are new settings, to be kept (as from the page)
    return setPairingMode(on);
  };
  ch.pairing = [] {
    cluster::PairMsg m;
    m.on = g_pairingMode;
    m.secondsLeft = static_cast<uint16_t>(pairingSecondsLeft());
    for (const SeenBulb &b : g_pairing.bulbs()) {
      if (b.known && !b.pairSent) continue;  // one of the lights already
      if (!b.gone && m.heard < 255) m.heard++;
      if (b.lightId && b.pairSent && m.paired < 255) m.paired++;
    }
    return m;
  };
  ch.onNetwork = [] { return g_net.mode() == Net::Mode::Wifi || g_net.mode() == Net::Mode::Ethernet; };
  ch.apClients = [] { return g_net.apOn() ? static_cast<int>(WiFi.softAPgetStationNum()) : 0; };
  ch.adopted = [](const adopt::Creds &c) {
    // Checked here, stored by the loop (not from inside the cluster link)
    NodeConfig next = g_cfg;
    std::string err;
    if (!c.cluster.empty()) {
      next.clusterName = c.cluster;
      memcpy(next.clusterKey, c.key, 16);
      next.clusterChannel = c.channel ? c.channel : 1;
    }
    if (!c.ssid.empty() && !wifi_trial::start(next, c.ssid, c.pass, err)) {
      g_log.printf("WARN adopt: %s\n", err.c_str());
      return false;
    }
    if (!validateConfig(next, err)) {
      g_log.printf("WARN adopt: %s\n", err.c_str());
      return false;
    }
    g_adoptedCfg.reset(new (std::nothrow) NodeConfig(next));
    if (!g_adoptedCfg) {
      g_log.printf("WARN adopt: no memory for the new settings\n");
      return false;
    }
    g_adoptedJoin = !c.cluster.empty();
    g_adoptedAt = millis() ? millis() : 1;
    return true;
  };
  ch.board = kBoard;
  ch.firmware = AETHER_FW_LABEL;
  ch.restart = [] {  // firmware taken over the cluster link is in (on trial, as for an upload)
    if (g_store.dirty()) g_store.saveNow(g_cfg);
    if (g_showStore.dirty()) g_showStore.saveNow(g_show);
    g_log.write("UPDATE installed over the cluster link: restarting onto it\n");
    delay(100);
    ESP.restart();
  };
  ch.health = [](bool batteries) {
    cluster::Health h;
    const Net::Mode m = g_net.mode();
    h.link = m == Net::Mode::Wifi       ? cluster::Link::Wifi
             : m == Net::Mode::Ethernet ? cluster::Link::Ethernet
             : g_net.apOn()             ? cluster::Link::AccessPoint
                                        : cluster::Link::None;
    h.wifiRssi = static_cast<int8_t>(m == Net::Mode::Wifi ? g_net.rssi() : 0);
    h.heapKB = static_cast<uint16_t>(ESP.getFreeHeap() / 1024);
    h.resetReason = static_cast<uint8_t>(diag::resetCode());
    h.crashes = static_cast<uint16_t>(diag::crashCount());
    // The battery lights this node reads, while their reading is fresh, with its age (A-125: the
    // ninth on never reached the others, and an old reading could win over a newer one)
    for (const FixtureConfig &f : g_cfg.fixtures) {
      if (!batteries) break;
      sidus::Battery b;
      uint32_t age = 0;
      if (!f.aputure || !sidus_mesh::battery(f.meshAddr, b, age) || age > sidus_mesh::kBatteryFreshMs) continue;
      if (h.batteries.size() >= cluster::kMaxBatteryFrame) break;
      cluster::LightBattery l;
      l.light = f.lightId, l.pct = b.pct, l.cable = b.cable(), l.minutes = b.minutes;
      l.ageS = static_cast<uint16_t>(age / 1000);
      h.batteries.push_back(l);
    }
    return h;
  };
  ch.wifiAgeS = [](const std::string &name) {
    for (const peers::Info &n : g_peers.nodes())
      if (n.name == name) return static_cast<int>((millis() - n.lastSeenMs) / 1000);
    return -1;
  };
  cluster_link::begin(ch);
  // An empty show that only exists because ours couldn't be read must not be published as the
  // newest version (every member would take it): this node holds "the oldest there is" instead,
  // so the cluster's show comes back to it.
  if ((g_showStore.unreadable() || g_showStore.lost()) && !g_cfg.clusterName.empty()) {
    if (g_showStore.lost()) g_log.write("WARN the show storage had to be formatted: taking the show from the cluster\n");
    cluster_link::joined();
  }
  if (!g_cfg.clusterName.empty()) g_log.printf("Cluster %s, channel %u\n", g_cfg.clusterName.c_str(), g_cfg.clusterChannel);

  g_log.printf("Name %s, universe %u, %u lights. Setup page: http://%s.local (own access point: http://192.168.4.1)\n",
               g_cfg.name.c_str(), g_cfg.universe, (unsigned)g_cfg.fixtures.size(), g_cfg.name.c_str());
  g_log.write("BOOT button: press = pairing mode, hold 3 s = access point, hold 10 s = reset network settings\n");
  g_console.printStatus();
  g_log.write("Type 'help' for commands ('net', 'config', 'wifi <name> <password>', 'pairmode on/off', 'go <scene>', 'cue go/back', 'release' too).\n> ");
}

// Battery lights (Aputure): which to ask and when is aether/battery_poll.h (T-24, tested). The
// ask gives the radio back as soon as there is something to send (A-78).
static BatteryPoll g_batteryPoll;
static void batteryLoop(uint32_t now) {
  const bool quiet = g_driver.idle() && !g_sidus.wants() && !g_sidus.onAir() && !g_pairing.scanning();
  const bool ready = sidus_mesh::keysLoaded() && !sidus_mesh::busy();
  const std::vector<FixtureConfig> &fx = g_cfg.fixtures;
  const int i = g_batteryPoll.pick(now, quiet, ready, fx.size(), [&](size_t k, uint8_t &misses) {
    const FixtureConfig &f = fx[k];
    if (!f.aputure || !g_node.sends(f.lightId)) return false;
    misses = sidus_mesh::batteryMisses(f.meshAddr);
    return true;
  });
  if (i >= 0) g_batteryPoll.asked(now, sidus_mesh::askBattery(fx[static_cast<size_t>(i)].meshAddr));
}

void loop() {
  ota_guard::loop(millis(), g_net.up(), ota_trial::giveUpAfter(g_cfg.apFallbackS));  // on the network, or its access point open
  diag::loop(millis());
  diag::stage(loop_stage::Console);  // (A-43: where the loop is, for a stuck report)
  while (Serial.available()) {
    const char c = static_cast<char>(Serial.read());
    if (c == aether::usb_frame::kMark) {  // a frame starts (anything half-typed stays as it was)
      g_inFrame = true;
      g_frame.clear();
      continue;
    }
    if (g_inFrame) {
      if (c == '\r' || c == '\n') {
        g_inFrame = false;
        usb_link::lineIn(g_frame, millis());
      } else if (g_frame.size() < aether::usb_frame::kMaxLine) {
        g_frame += c;
      }
      continue;
    }
    if (c == '\r' || c == '\n') {
      if (!g_line.empty()) {
        g_log.write("\n");
        if (!nodeCommand(g_line) && !sidus_mesh::command(g_line)) g_console.handleLine(g_line);
        g_line.clear();
        g_log.write("> ");
      }
    } else if (c == 0x08 || c == 0x7f) {
      if (!g_line.empty()) g_line.pop_back();
    } else if (g_line.size() < 200) {
      g_line += c;
      Serial.write(c);  // echo
    }
  }
  usb_link::loop(millis(), g_cfg.name.c_str());  // the page over the USB cable

  const uint32_t now = millis();
  if (AETHER_BUTTON_PIN >= 0) {
    switch (g_button.update(digitalRead(AETHER_BUTTON_PIN) == LOW, now)) {
      case ButtonGesture::Event::Press:
        setPairingMode(!g_pairingMode);
        break;
      case ButtonGesture::Event::HoldAp:
        g_log.write("BUTTON access point on until restart\n");
        g_net.startAccessPoint();
        break;
      case ButtonGesture::Event::HoldReset:
        g_log.write("BUTTON network settings and passwords reset (lights and mesh key kept). Restarting.\n");
        resetNetwork(g_cfg);
        wifi_trial::forget();
        g_store.acceptLoss();
        g_store.saveNow(g_cfg);
        delay(500);
        ESP.restart();
        break;
      default:
        break;
    }
  }
  if (g_pairingMode && static_cast<int32_t>(now - g_pairingUntil) >= 0) setPairingMode(false);

  diag::stage(loop_stage::Network);
  g_net.loop();
  switch (wifi_trial::loop(g_cfg, WiFi.status() == WL_CONNECTED, now)) {
    case 1:
      g_log.printf("Wi-Fi: joined %s, keeping it\n", wifi_trial::ssid().c_str());
      if (!g_cfg.clusterName.empty()) g_cfg.clusterChannel = cluster_link::wifiChannel();  // the cluster moved with it
      g_store.saveNow(g_cfg);
      break;
    case -1:
      g_log.printf("WARN Wi-Fi: couldn't join %s, going back to the old network\n", wifi_trial::ssid().c_str());
      g_store.saveNow(g_cfg);
      delay(300);
      ESP.restart();
      break;
    default:
      break;
  }
  if (g_net.generation() != g_netGen) {
    g_netGen = g_net.generation();
    restartUdp();
    printNet();
    g_ntpStale = true;  // new network: start NTP again
  }
  diag::stage(loop_stage::Clock);
  clockLoop(now);
  kept_show::loop(now, g_playback, g_node, g_cfg);  // (A-77)
  diag::stage(loop_stage::Peers);
  peersLoop(now);
  diag::stage(loop_stage::Cluster);
  cluster_link::loop();
  if (g_adoptedAt) {
    // A moment for the answer to go out (and again, if the adopting node asks again)
    static bool stored = false;
    if (!stored) {
      stored = true;
      g_cfg = *g_adoptedCfg;
      g_adoptedCfg.reset();
      configChanged();
      if (g_adoptedJoin) cluster_link::joined();  // the cluster's settings and show replace ours
      g_store.acceptLoss();
      g_store.saveNow(g_cfg);
      g_log.write("Adopted: restarting onto the network\n");
    }
    if (millis() - g_adoptedAt >= 1500) ESP.restart();
  }
  diag::stage(loop_stage::Inputs);
  if (g_sacnOpen) pollUdp(g_sacnUdp, sacn::kPort);
  if (g_artOpen) pollUdp(g_artUdp, artnet::kPort);
  if (g_oscOpen) {
    for (int i = 0; i < 8; i++) {
      IPAddress from;
      const int len = g_oscUdp.read(g_rx, 512, from);  // (512, as before)
      if (len <= 0) break;
      g_web.onOsc(g_rx, static_cast<size_t>(len));
    }
  }

  diag::stage(loop_stage::Playback);
  g_pairing.tick();
  g_console.syncPairedLights();
  syncPairedLights();
  syncKeyFromConsole();
  g_playback.tick();
  g_node.tick();
  g_test.tick();
  sidus_mesh::setOutputWaiting(!g_driver.idle() || g_sidus.wants());  // (A-78: a battery read gives way)
  diag::stage(loop_stage::Aputure);
  if (sidus_mesh::loop()) {  // otherwise an Aputure pairing or reset has the radio
    g_router.tick();
    radioWatch(now);
  } else {
    g_radioRefusedSince = 0;  // (the light drivers aren't trying)
  }
  bluetoothRetry(now);
  aputurePaired();
  // Another member has our Sidus address, it has used all its sequence numbers, or the keys and
  // the address came from elsewhere: a fresh address. Not while a pairing or a battery read is
  // using the old one, and in a cluster once the other members are known (so it isn't theirs).
  static uint32_t lastAddrCheck = 0;
  if (now - lastAddrCheck >= 1000) {
    lastAddrCheck = now;
    // (not while a newer version of the cluster's settings is still on its way either: the list
    // of used addresses in it is the one to choose against)
    const bool waitForCluster = !g_cfg.clusterName.empty() && cluster_link::core().behind();
    if (!sidus_mesh::busy() && strcmp(cluster_link::role(), "starting") != 0 && !waitForCluster) {
      const char *why = g_sidusMoveWhy;
      g_sidusMoveWhy = nullptr;
      if (!why && sidus_mesh::addressSpent())
        why = sidusSeqSpent(sidus_mesh::sequence()) ? "the old one has used all its sequence numbers"
                                                    : "these keys and that address came from another node or a backup";
      if (why) takeFreshSidusAddr(why);
      // The address this node sends from goes on the cluster's list of used ones (so no node takes
      // it while this one is switched off). The cluster link sees the change and publishes it.
      else if (g_cfg.hasSidusKeys && useSidusAddr(g_cfg, g_cfg.sidusAddr)) g_store.markDirty(now);
    }
  }
  batteryLoop(now);
  diag::stage(loop_stage::Web);
  g_web.loop();
  diag::stage(loop_stage::Store);
  g_store.loop(g_cfg, now);
  g_showStore.loop(g_show, now);
  diag::stage(loop_stage::Other);
  updateLed();

  static uint32_t lastDropped = 0;
  if (g_scanner.dropped() != lastDropped) {
    lastDropped = g_scanner.dropped();
    g_log.printf("WARN scan buffer full, %lu results dropped\n", (unsigned long)lastDropped);
  }
  static uint32_t lastScanBeat = 0;
  if (g_scanner.scanning() && now - lastScanBeat >= 10000) {
    lastScanBeat = now;
    g_log.printf("SCAN heard=%lu fastcon=%lu start=%d\n", (unsigned long)g_scanner.reportsHeard(),
                 (unsigned long)g_scanner.fastconHeard(), g_scanner.startStatus());
  }
  const uint32_t errs = Esp32Advertiser::asyncErrors;
  if (errs != g_lastAsyncErrors) {
    g_log.printf("WARN Bluetooth controller reported %lu advertising errors\n", (unsigned long)errs);
    g_lastAsyncErrors = errs;
  }
}
