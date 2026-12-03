// Who may do what over the web API, and what text from the network is safe to keep. Pure C++, so
// the rules can be tested without a web server: web.cpp gathers the facts and acts on the answer.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace aether {
namespace access {

// What a request needs (0.31.0):
//   Control  running the show: lights, scenes, cues, masters, effects, Locate. Open to whoever
//            reaches the node, unless the page is locked (Setup > Security): then the API token
//            (for Companion) or the admin login.
//   Admin    changing the node: settings, the show file, pairing, tests, restart. The admin login;
//            the token isn't enough.
//   Risky    what takes a node over or gives its keys away: firmware, backup and restore, factory
//            reset, cluster membership, the token itself. The admin login.
// With no admin password set, everything is open, from any network: the page says so until one is
// set. (Before 0.31.0 Risky was only taken over the node's own access point then, so the first
// password couldn't be set from the network the node was on; and running the show asked for the
// login with every light touched.)
enum class Level : uint8_t { Control, Admin, Risky };

struct Who {
  bool passwordSet = false;  // an admin password exists
  bool adminOk = false;      // the request carries it
  bool tokenOk = false;      // the request carries the API token
  bool ownAp = false;        // the request arrived over the node's own access point
  bool lockControl = false;  // the page is locked: running the show needs a login too
};

enum class Verdict : uint8_t { Allow, Login, Locked };
Verdict decide(Level need, const Who &w);

// A page's Origin that another node's page could have: http://<private IPv4>[:port] or
// http://<name>.local[:port]. The address is read as numbers ("http://10.evil.example" is not one).
bool privateOrigin(const std::string &origin);
// A name a node can be reached by on a local network, as it arrives in the Host header: an IPv4
// address, a name with no dot, or a name under .local, .lan, .home, .home.arpa, .internal or
// .localdomain. Never a name from the public DNS: a site on the internet can point its own name
// at a node's address after the page has loaded ("DNS rebinding"), and its requests then arrive
// with matching Origin and Host.
bool localHost(const std::string &host);
// How a request was sent, as far as it matters for telling another node's page from a form on
// someone else's page: a browser attaches the operator's stored login to a form it submits, but
// a form can't send JSON or a header of its own, and a script that can gets no stored login.
struct How {
  bool reads = false;  // GET, HEAD or OPTIONS: changes nothing
  bool json = false;   // Content-Type: application/json
  bool mark = false;   // carries an X-AetherNode header
};
// Whether a request with this Origin header may change anything on a node reached as `host` (its
// Host header). No Origin: not a browser page (Companion, curl), allowed. The node's own page:
// allowed, if the node was reached by a local name (localHost). Another node's page: only on the
// routes made for that (`crossNode`), and only sent the way such a page sends it (How), not as a
// form. Anything else is some other site's page using the operator's browser, and is refused.
bool originAllowed(const std::string &origin, const std::string &host, bool crossNode, const How &how);

// Text that arrived unauthenticated (node-list heartbeats, adopt beacons) before it's stored or
// shown. hostText keeps what a node name or ID can hold (a-z, 0-9, '-', made lower case);
// plainText drops control characters and the ones that mean something to HTML or script.
std::string hostText(const std::string &s, size_t max = 32);
std::string plainText(const std::string &s, size_t max = 32);

// The access-point password every node starts with, and a cluster's unless one is chosen (0.30.1:
// the same word everywhere, so the first node is easy to join; 0.19.15 to 0.30.0 made a random
// one per board). Whoever knows it can join: an admin password keeps them from changing anything.
constexpr const char *kDefaultApPass = "aethernode";

// A new admin password (POST /api/config) has at least 8 characters (A-119). One stored before
// this rule keeps working, and clearing it is its own matter (a Risky change).
constexpr size_t kMinAdminPass = 8;
inline bool adminPassOk(const std::string &before, const std::string &after) {
  return after == before || after.empty() || after.size() >= kMinAdminPass;
}

// Wrong logins (A-119): several guesses a second used to run for ever, each taking main-loop time.
// An address that gets the admin password or the API token wrong kMaxFails times, each within
// kHoldMs of the last, is held off for kHoldMs: its requests that need a login are answered 429
// without being checked. A login that works clears its count. When all kSlots are taken by held
// addresses (many guessing at once), any other address is held too, until a slot frees.
class LoginGuard {
 public:
  static constexpr uint8_t kMaxFails = 5;
  static constexpr uint32_t kHoldMs = 30000;
  static constexpr size_t kSlots = 16;
  bool held(uint32_t ip, uint32_t now) const;
  void failed(uint32_t ip, uint32_t now);
  void passed(uint32_t ip);

 private:
  struct Slot {
    uint32_t ip = 0, lastMs = 0;
    uint8_t fails = 0;
  };
  Slot slots_[kSlots];
  static bool live(const Slot &s, uint32_t now) { return s.fails && now - s.lastMs < kHoldMs; }
};

}  // namespace access
}  // namespace aether
