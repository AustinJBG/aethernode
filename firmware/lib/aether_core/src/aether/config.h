// Node settings: what's stored on the board (NVS) and edited from the setup page. Pure C++.
//
// The stored form is JSON, the same text the setup page sends and a backup holds. Secrets (Wi-Fi
// and admin passwords, the mesh key) are write-only: the public JSON only says whether they're set.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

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
  // Aputure light (Sidus Mesh, a Bluetooth SIG Mesh node) instead of a BR Mesh bulb. Set when it's
  // paired: its unicast address in the node's Sidus mesh, its element count and its device key
  // (a secret, for configuring or resetting it). `bulb` holds its device UUID (hex).
  bool aputure = false;
  uint16_t meshAddr = 0;
  uint8_t elements = 1;
  uint8_t devKey[16] = {0};
  uint16_t kelvin = 5600;  // the colour temperature its white is made at, 2000-10000
  bool sidusRgb = false;   // colours as the light's native RGB; false = HSI (hue, saturation)
  // The fastest its intensity moves, % a second in 1% steps (a faster fader or fade is followed
  // at this speed), 0 = as set, 255 = its type's default (NodeConfig aputureSpeed, bulbSpeed)
  uint8_t speed = 255;
  // In a cluster: the node that sends to it (its ID, the Wi-Fi MAC), 0 = the leader. If that
  // node is gone, the leader does.
  uint64_t sentBy = 0;
  // Where it is on the Programmer's map (0.33.0): x and y, 0-255 from the top left. Not placed yet:
  // the page sets it out in a grid with the others. Shared by a cluster, like the groups.
  bool placed = false;
  uint8_t x = 0, y = 0;
};

// A named set of lights: selected together on the Live tab, and a target for the API
// (/api/fixture/g<id>). Lights are kept in order; ones no longer patched are dropped.
struct GroupConfig {
  uint8_t id = 0;  // 1-255
  std::string name;
  std::vector<uint8_t> lights;
};
constexpr size_t kMaxGroups = 32;
// Room planned for the settings as JSON: 102 lights (a universe of 5-channel ones), every one an
// Aputure light with a 32-character name, and 32 groups of all of them, come to about 44 KB.
// validateConfig allows more (255 one-channel lights, about 83 KB with every name and group at its
// longest; found by test_config's largest-config test). Settings too big for the filesystem (128 KB,
// shared with the show) are not saved: settings_store.cpp keeps the last saved copy and warns. NVS,
// where they were before 0.21.0, held about 5 KB (A-110).
constexpr size_t kSettingsBudget = 48 * 1024;

// Where the release workflow publishes the update feed: the project's GitHub Pages site (README.md)
constexpr const char *kDefaultOtaFeed = "https://austinjbg.github.io/aethernode/ota/latest.json";

struct NodeConfig {
  std::string name = "aethernode";  // mDNS host name and access-point name
  // Network
  std::string wifiSsid;
  std::string wifiPass;
  std::string apPass = "aethernode";  // WPA2: 8-63 characters
  bool forceAp = false;               // start the access point straight away
  uint32_t apFallbackS = 30;          // join Wi-Fi for this long before starting the access point
  // A fixed address instead of one from the network (DHCP): all blank = automatic. Ethernet's on a
  // wired board, the Wi-Fi's otherwise. The DNS server is optional (the gateway is used).
  std::string staticIp, staticMask, staticGateway, staticDns;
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
  // While several bulbs wait for a value (a fader or fade over a group): each one's first send
  // lasts bulbBusyMs (0 = sendMs), with bulbGapMs between them. Shorter brings the last bulb's
  // value sooner (less ripple across a group); too short and bulbs miss values, which the resend
  // 120 ms later repairs. 0.29.0's defaults: 20 ms and 3 ms (before: 20 and 10).
  uint16_t bulbBusyMs = 20;  // 0, or 5-100 (10-100 before 0.33.2)
  uint16_t bulbGapMs = 3;    // 1-20
  // Group send (0.35.0): when every bulb is due the same value, one packet for the whole pairing
  // group instead of one each, with the layout a bulb test found ('gx', docs/protocol-notes.md).
  // Off by default: the packet reaches every bulb paired into the group, this node's or not.
  bool bulbGroupSend = false;
  uint8_t bulbGroupKind = 4;  // 0-15
  uint8_t bulbGroupAddr = 1;  // 0-255
  // Each type's default speed (see FixtureConfig::speed), % a second, 0 = as set. An Aputure
  // light takes about 15 messages a second; the bulbs share about 16 a second between them.
  uint8_t aputureSpeed = 15, bulbSpeed = 15;
  // Updates (see ota_feed.h, web/ota.js): the feed the page reads for new firmware (https, "" =
  // never), and whether the page looks at it when it opens (and every 6 hours while it stays
  // open). Nothing installs unless someone presses Install. Shared across a cluster.
  std::string otaFeed = kDefaultOtaFeed;
  bool otaAutoCheck = false;
  // Security
  std::string adminPass;  // empty = no login needed for changes
  // The password was removed on purpose (Setup > Security > Remove). Shared with the cluster: a
  // member with no password that publishes its settings doesn't take away the others', unless
  // this says someone meant it. (After an update from before 0.19.15, where each node had its
  // own, whichever node published last blanked everyone's.)
  bool adminPassCleared = false;
  // With an admin password: running the show needs the login (or the API token) too, and the page
  // opens on its login (Setup > Security > Lock the page). Shared by the cluster.
  bool lockPage = false;
  std::string apiToken;   // for Companion and scripts: ?token= or "Authorization: Bearer"
  // The password of the cluster's access point, chosen by the user (8-63 characters). "" = the one
  // made from the cluster key. Shared by every member, like the admin password.
  std::string clusterApPass;
  // Lights
  bool hasMeshKey = false;
  uint8_t meshKey[4] = {0, 0, 0, 0};
  uint8_t pairGroup = 1;
  // Aputure (Sidus Mesh) network: made by the node when it pairs its first Aputure light, and
  // kept in backups (and, later, shared across a cluster) so the lights never need re-pairing.
  // sidusAddr is this node's own address in it; each node of a cluster gets its own.
  bool hasSidusKeys = false;
  uint8_t sidusNetKey[16] = {0};
  uint8_t sidusAppKey[16] = {0};
  uint32_t sidusIv = 0;
  uint16_t sidusAddr = 0x0001;
  // Every address a node has sent from with these keys: this node's, the ones it has left, the
  // other members' (theirs too while they're switched off). None is ever taken again: the lights
  // remember how far each one counted (see sidusSeqSpent in sidus.h), and a node that started
  // from 1 on a used address would be ignored. Shared across a cluster and kept in backups, in
  // order. Settings read in only ever add to it.
  std::vector<uint8_t> sidusUsed;
  // Cluster (see cluster.h): an empty name means this node isn't in one. The key (a secret)
  // seals the cluster link, the channel is the Wi-Fi channel the link runs on (every member's
  // Wi-Fi must use it), and the lowest priority leads.
  std::string clusterName;
  uint8_t clusterKey[16] = {0};
  uint8_t clusterChannel = 1;    // 1-13
  uint8_t clusterPriority = 100;  // 0-255
  // The other members' network addresses (0.36.0), e.g. "10.10.0.164, 10.10.0.208": cluster
  // frames go to each over UDP as well as by broadcast, for a network that doesn't pass
  // broadcasts between its access points. Optional: members are found by broadcast and by their
  // Hellos too. This node's own (not shared).
  std::string clusterPeers;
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

// What a cluster's members share: the settings from configToJson(cfg, true), the admin password
// and API token included (one login for the cluster), without this node's own: its name,
// network and access-point passwords, Sidus address, cluster fields, and its
// inputs, sources and clock (universe, start address, sACN/Art-Net/OSC, local priority, time zone).
std::string sharedConfigJson(const NodeConfig &cfg);
// Applies another member's sharedConfigJson. Any per-node field in it is ignored.
// more: set when this node's sidusUsed holds addresses the sender's didn't (the lists are joined,
// and this node should publish the result so every member has all of them).
bool applySharedConfigJson(const std::string &json, NodeConfig &cfg, std::string &err, bool *more = nullptr);
// The fields sharedConfigJson leaves out (null-terminated list)
extern const char *const kPerNodeFields[];

// Whether a node may be adopted over the radio (given a Wi-Fi network and a cluster by whoever
// asks, with no login): only a node nobody has set up yet. One with a network, a cluster, an
// admin password or a show of its own is somebody's, and is joined from its own page instead.
bool adoptable(const NodeConfig &cfg, bool hasShow, bool onNetwork);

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

// Lowest light ID not in use, or 0 if all 255 are
uint8_t freeLightId(const NodeConfig &cfg);
// Unicast address for the next Aputure light: above every light's elements, from 0x0100 up (the
// addresses below are for the nodes themselves). 0 if the mesh is full.
uint16_t nextSidusAddress(const NodeConfig &cfg);
// True if going from `a` to `b` changes a setting that hands the node to whoever sets it: the
// admin password, the API token, the access-point password, the cluster it's in, or where its
// updates come from. On a node with no admin password these are only taken over its own access
// point (web.cpp): from the network anyone could set the password first and own the node.
bool handsOverNode(const NodeConfig &a, const NodeConfig &b);

// An address for a node itself (1-255) that nothing has sent from: not this node's present one,
// not in sidusUsed, not a light's, not one in `inUse` (the members heard now). 0 if none is left.
uint16_t freshSidusAddr(const NodeConfig &cfg, const std::vector<uint16_t> &inUse);
// Notes an address as sent from, never to be taken again. True if it wasn't there yet (0 and
// anything over 255 are ignored).
bool useSidusAddr(NodeConfig &cfg, uint16_t addr);
// A backup is about to replace the settings: what this node knows about used sender addresses
// goes into the restored settings too (its own address and its list), when the backup is for the
// same Sidus network. A backup is older than the node it's restored onto.
void keepSidusUsed(const NodeConfig &current, NodeConfig &restored);
// Adds a paired Aputure light with a free light ID at the next free DMX address. Returns its ID,
// or 0 if there's no room.
uint8_t addAputureLight(NodeConfig &cfg, uint16_t meshAddr, uint8_t elements, const uint8_t devKey[16],
                        const std::string &uuidHex);

// Builds the patch for the node's universe.
void buildPatch(const NodeConfig &cfg, Patch &patch);

// Resets the network settings and passwords to defaults (BOOT held 10 s), and leaves the cluster.
// Keeps the name, mesh key and lights, so the rig still works and nothing has to be re-paired.
void resetNetwork(NodeConfig &cfg);

const char *personalityName(Personality p);

}  // namespace aether
