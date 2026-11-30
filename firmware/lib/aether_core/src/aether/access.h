// Who may do what over the web API, and what text from the network is safe to keep. Pure C++, so
// the rules can be tested without a web server: web.cpp gathers the facts and acts on the answer.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace aether {
namespace access {

// What a request needs:
//   Control  running the show: lights, looks, cues, masters, effects, Locate. The API token (for
//            Companion) or the admin login.
//   Admin    changing the node: settings, the show file, pairing, tests, restart. The admin login;
//            the token isn't enough.
//   Risky    what takes a node over or gives its keys away: firmware, backup and restore, factory
//            reset, cluster membership, the token itself. The admin login. And while no admin
//            password is set (a new node), only over the node's own access point: on a shared
//            network these are locked until a password exists.
enum class Level : uint8_t { Control, Admin, Risky };

struct Who {
  bool passwordSet = false;  // an admin password exists
  bool adminOk = false;      // the request carries it
  bool tokenOk = false;      // the request carries the API token
  bool ownAp = false;        // the request arrived over the node's own access point
};

enum class Verdict : uint8_t { Allow, Login, Locked };
Verdict decide(Level need, const Who &w);

// A page's Origin that another node's page could have: http://<private IPv4>[:port] or
// http://<name>.local[:port]. The address is read as numbers ("http://10.evil.example" is not one).
bool privateOrigin(const std::string &origin);
// Whether a request with this Origin header may change anything on a node reached as `host` (its
// Host header). No Origin: not a browser page (Companion, curl), allowed. The node's own page:
// allowed. Another node's page: only on the routes made for that (`crossNode`). Anything else is
// some other site's page using the operator's browser, and is refused.
bool originAllowed(const std::string &origin, const std::string &host, bool crossNode);

// Text that arrived unauthenticated (node-list heartbeats, adopt beacons) before it's stored or
// shown. hostText keeps what a node name or ID can hold (a-z, 0-9, '-', made lower case);
// plainText drops control characters and the ones that mean something to HTML or script.
std::string hostText(const std::string &s, size_t max = 32);
std::string plainText(const std::string &s, size_t max = 32);

// A node's own access-point password: 8 characters, made once at first boot (it used to be the
// same published word on every node)
constexpr const char *kOldDefaultApPass = "aethernode";
std::string randomApPass(uint32_t (*rnd)());

}  // namespace access
}  // namespace aether
