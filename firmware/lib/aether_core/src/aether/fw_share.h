// Nodes bringing each other up to date (0.32.0). Pure C++.
//
// A node serves its own firmware (GET /api/firmware/self, with its version and board), and a node
// on older firmware for the same board fetches it from there and installs it (POST
// /api/update/pull), with the same trial, rollback and health check as an upload (ota_guard). The
// page's "Bring every node up to this one's version" asks each node in turn, one at a time, and
// waits for each to pass its health check before the next. A node too old to fetch is sent the
// firmware by the page itself, as Update all does.
//
// Here: which nodes to bring up and in what order, whether a node should take a given firmware,
// the ticket a node gives the page for others to fetch its firmware with, and the answer's head.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace aether {
namespace fw_share {

// A version label, "0.31.0 Alpha": its three numbers. ok false if it doesn't start with them.
struct Version {
  int major = 0, minor = 0, patch = 0;
  bool ok = false;
};
Version parseVersion(const std::string &label);
// < 0 if a is older than b, 0 the same numbers, > 0 newer. A label that can't be read is older
// than any that can (two unreadable ones are the same).
int compare(const std::string &a, const std::string &b);

// Why a node running `ourFw` on `ourBoard` must not install `theirFw` built for `theirBoard`, or
// "" if it should: only the same board (an image for the other board takes a WT32-ETH01 off its
// network, A-54), and only newer (this is for catching up, not going back).
std::string refuse(const std::string &ourFw, const std::string &ourBoard, const std::string &theirFw,
                   const std::string &theirBoard);

// A node on the Nodes list, as far as the plan needs it
struct Node {
  std::string name;
  std::string ip;
  std::string fw;
  std::string board;
  bool trial = false;  // running new firmware on trial right now
  bool clash = false;  // two devices answer as it (heartbeats aren't signed)
  bool leader = false; // leads this node's cluster
};
struct Skip {
  std::string name;
  std::string why;
};
struct Plan {
  std::vector<Node> steps;  // in this order, one at a time
  std::vector<Skip> skipped;
};
// The nodes to bring up to `selfFw` (this node's, on `selfBoard`): every other node on the same
// board with older firmware. A cluster's leader goes last, so the lead passes to a member that's
// up to date already (each restart hands the lead on); the rest by name.
Plan plan(const std::string &selfFw, const std::string &selfBoard, const std::vector<Node> &nodes);

// A private IPv4 address (10/8, 172.16/12, 192.168/16, 169.254/16): where a node fetches from.
// Anything else (a name, a public address, a port) is refused.
bool privateIpv4(const std::string &ip);

// What lets another node fetch this node's firmware without its admin login: given to a page that
// has it (POST /api/firmware/ticket), for kTicketMs. 32 hex characters.
class Ticket {
 public:
  static constexpr uint32_t kTicketMs = 20 * 60 * 1000;
  // A new ticket from 16 random bytes, good from nowMs for kTicketMs
  const std::string &issue(const uint8_t random[16], uint32_t nowMs);
  // The ticket is this one and hasn't run out (compared in constant time)
  bool check(const std::string &t, uint32_t nowMs) const;
  void clear() { value_.clear(); }

 private:
  std::string value_;
  uint32_t at_ = 0;
};

// The head of the answer to GET /api/firmware/self
struct Head {
  int status = 0;
  long length = -1;     // Content-Length, -1 = none
  std::string fw;       // X-AetherNode-Version
  std::string board;    // X-AetherNode-Board
  std::string md5;      // X-AetherNode-MD5: 32 hex characters, or ""
};
// Reads the status line and headers (up to the blank line). False if it isn't an HTTP answer.
bool parseHead(const std::string &text, Head &h);

}  // namespace fw_share
}  // namespace aether
