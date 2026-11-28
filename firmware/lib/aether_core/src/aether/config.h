// Node settings: what's stored on the board (NVS) and edited from the setup page. Pure C++.
//
// The stored form is JSON, the same text the setup page sends and a backup holds. Secrets (Wi-Fi
// and admin passwords, the mesh key) are write-only: the public JSON only says whether they're set.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "dmx_out.h"
#include "patch.h"

namespace aether {

struct FixtureConfig {
  uint8_t lightId = 0;   // BR Mesh light ID
  uint16_t address = 1;  // first DMX channel on the node's universe
  Personality personality = Personality::Ch5;
  std::string name;
  bool whiteRgb = false;  // white always from the RGB LEDs; false = auto (white LEDs for white alone)
  uint8_t rgbWhite[3] = {255, 255, 255};  // R, G, B that make white from the RGB LEDs (see RgbWhite)
  // Undecoded bytes from the bulb's pairing advert (hex), kept to work out bulb models and which
  // LEDs they have. Empty for lights paired before we recorded it.
  std::string bulb;
  // DMX fixture (driven over the DMX output, not BR Mesh): where it sits on the output universe
  // and its channel layout. `address` and `personality` are still its input channels.
  bool dmx = false;
  uint16_t outAddress = 1;
  std::vector<DmxChannel> layout;
};

// A named set of lights: selected together on the Live tab, and a target for the API
// (/api/fixture/g<id>). Lights are kept in order; ones no longer patched are dropped.
struct GroupConfig {
  uint8_t id = 0;  // 1-255
  std::string name;
  std::vector<uint8_t> lights;
};
constexpr size_t kMaxGroups = 32;

struct NodeConfig {
  std::string name = "aethernode";  // mDNS host name and access-point name
  // Network
  std::string wifiSsid;
  std::string wifiPass;
  std::string apPass = "aethernode";  // WPA2: 8-63 characters
  bool forceAp = false;               // start the access point straight away
  uint32_t apFallbackS = 30;          // join Wi-Fi for this long before starting the access point
  // Inputs
  uint16_t universe = 1;  // sACN numbering; Art-Net port-address universe - 1
  uint16_t startAddress = 1;
  bool sacn = true;
  bool artnet = true;
  bool multicast = false;  // also join the sACN multicast group (wired links only)
  bool osc = true;          // OSC input (see osc.h)
  uint16_t oscPort = 8000;  // 1024-65535
  // Clock (for the schedule): POSIX time zone, e.g. "GMT0BST,M3.5.0/1,M10.5.0", and NTP server
  std::string tz = "UTC0";
  std::string ntp = "pool.ntp.org";
  // Local control (Live, scenes, cues) as an sACN-style priority: below the console's (100 by
  // default) it's a backup that the console overrides; above, it overrides the console
  uint8_t localPriority = 50;  // 1-200
  // Output: how long each BR Mesh command is on air. Shorter is faster but more can be missed.
  uint16_t sendMs = 50;  // 20-100
  // DMX output for DMX fixtures: "off", "sacn" or "artnet", to a CRMX/DMX gateway or any receiver.
  // Destination blank = sACN multicast for the universe / Art-Net broadcast; else an IPv4 address.
  std::string dmxOut = "off";
  uint16_t dmxUniverse = 2;  // sACN numbering (Art-Net port-address = universe - 1)
  std::string dmxDest;
  uint8_t dmxPriority = 100;  // sACN priority, 1-200
  // Security
  std::string adminPass;  // empty = no login needed for changes
  std::string apiToken;   // for Companion and scripts: ?token= or "Authorization: Bearer"
  // Lights
  bool hasMeshKey = false;
  uint8_t meshKey[4] = {0, 0, 0, 0};
  uint8_t pairGroup = 1;
  std::vector<FixtureConfig> fixtures;
  std::vector<GroupConfig> groups;
};

// The group with this id, or nullptr
const GroupConfig *findGroup(const NodeConfig &cfg, uint8_t id);

// JSON for storage and backup (includeSecrets) or for the setup page (secrets left out).
std::string configToJson(const NodeConfig &cfg, bool includeSecrets);

// Applies the fields present in `json` over `cfg`. Fields left out keep their value; a
// "fixtures" array replaces the whole list, and so does a "groups" array. Empty secret strings are ignored (write-only fields
// in the page are blank unless you type a new value), except "wifiPass" when "wifiSsid" changes.
// On any error `cfg` is left unchanged and `err` says what's wrong.
bool applyConfigJson(const std::string &json, NodeConfig &cfg, std::string &err);

// Checks every field; used by applyConfigJson.
bool validateConfig(const NodeConfig &cfg, std::string &err);

// True if two configs need a restart to apply (network settings changed).
bool networkChanged(const NodeConfig &a, const NodeConfig &b);

// Next free DMX address on the node's universe for a fixture of this personality, or 0 if full.
uint16_t nextFreeAddress(const NodeConfig &cfg, Personality p = Personality::Ch5);

// Adds a paired light at the next free address (5-channel), named "Light <id>". Returns false if
// the universe is full. Already listed: returns true and changes nothing.
bool addLight(NodeConfig &cfg, uint8_t lightId);
bool removeLight(NodeConfig &cfg, uint8_t lightId);
std::vector<uint8_t> lightIds(const NodeConfig &cfg);

// The DMX output fixtures (DMX lights only)
std::vector<DmxOutFixture> dmxFixtures(const NodeConfig &cfg);
// Next free output address for a layout of `channels`, or 0 if the output universe is full
uint16_t nextFreeOutAddress(const NodeConfig &cfg, size_t channels);
// Lowest light ID not used yet, or 0
uint8_t freeLightId(const NodeConfig &cfg);
// "a.b.c.d" -> 4 bytes
bool parseIpv4(const std::string &s, uint8_t out[4]);

// Builds the patch for the node's universe.
void buildPatch(const NodeConfig &cfg, Patch &patch);

// Resets the network settings and passwords to defaults (BOOT held 10 s). Keeps the name, mesh
// key and lights, so the rig still works and nothing has to be re-paired.
void resetNetwork(NodeConfig &cfg);

const char *personalityName(Personality p);

}  // namespace aether
