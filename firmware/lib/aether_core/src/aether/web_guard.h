// What keeps a slow or silent web client from holding the main loop (the lights stop while it
// does). Pure C++: web.cpp feeds these what has arrived and acts on the answer, without waiting.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace aether {
namespace web_guard {

// ---- the live-update (WebSocket) handshake ------------------------------------------------------
// The request header is collected as it arrives, over as many loop passes as it takes.
constexpr size_t kWsMaxHeader = 1024;  // a browser's is about 500 bytes
constexpr uint32_t kWsHandshakeMs = 600;  // from connecting to the blank line, or it's dropped

enum class Ws { More, Bad, Ready };
// Adds `n` bytes to `head`. Ready: the blank line has arrived and `key` holds the request's
// Sec-WebSocket-Key. Bad: too long, or it ended with no usable key. More: keep collecting.
// `origin` and `host`, when given, get the Origin and Host headers ("" when there is none).
Ws wsFeed(std::string &head, const char *data, size_t n, std::string &key, std::string *origin = nullptr,
          std::string *host = nullptr);
// Whether a page with this Origin may open the live connection of a node reached as `host`: no
// Origin (not a browser page), the node's own page, or another node's (access::originAllowed, as
// for a read). A WebSocket isn't held back by the browser the way a read is, so any site's page
// could watch the live status before (A-83).
bool wsOriginAllowed(const std::string &origin, const std::string &host);

// ---- HTTP requests ---------------------------------------------------------------------------------
// The server reads a request in one go, waiting for whatever hasn't arrived: up to 5 s a gap for
// a body, with no limit at all inside a form upload, and all of it before any login is checked.
// So nothing is handed to it that could make it wait:
//   - a request is handed over once it has all arrived: its header, and a body small enough to
//     sit in the socket's buffer. One that hasn't after kRequestMs is dropped.
//   - a body too big for that is only read for the few routes that take one (the show, the
//     settings, a restore), and only from someone allowed to use that route
//   - a form upload is only read at the firmware route, from someone allowed to update, and that
//     route takes nothing else (handed anything else, the server called the upload code with no
//     upload: a crash, from one request with no login)
//   - anything the gate can't judge is refused: a length that isn't a number, a header given
//     twice (the server takes the last one)
// The gate can only look at the first network packet. A header that came in more than one is
// collected off the socket and served by web.cpp itself (heldGate, below), up to the window; an
// upload or a large body has to have its header in the first packet, as every browser sends it.
constexpr size_t kPeek = 1436;          // how much of the start web.cpp looks at (one packet)
constexpr size_t kWindow = 4096;        // a request up to this size is waited for in full
constexpr uint32_t kRequestMs = 2000;   // how long, from its first bytes

// What the start of a request says
struct Head {
  bool complete = false;  // its blank line has arrived (CR LF CR LF, which the server's parser needs)
  bool bad = false;       // can't be judged: no request line, a length that isn't digits, a header given twice
  size_t headLen = 0;     // up to and including the blank line
  std::string method, path, query;  // path without the "?..." part
  bool hasLength = false;
  unsigned long length = 0;  // Content-Length
  bool form = false;         // a multipart form (an upload)
  bool json = false;         // Content-Type: application/json
  bool encoded = false;      // Content-Type: application/x-www-form-urlencoded
  bool mark = false;         // an X-AetherNode header (another node's page sends it with an upload)
  std::string authorization, origin, host;
};
Head readHead(const char *peek, size_t n);
// The header lines of a request whose head is `headLen` long: name and trimmed value, in order
std::vector<std::pair<std::string, std::string>> headers(const char *p, size_t headLen);


// What this request may bring: web.cpp decides from its path and who sent it
struct Limits {
  bool form = false;      // may send a form upload
  bool formOnly = false;  // the route takes a form upload and nothing else
  size_t maxBody = 0;     // a body bigger than the window may be this long (0: none)
  int denied = 0;         // the status to answer with when it brings one it may not (0: 415 or 413)
};

enum class Gate {
  Parse,     // complete, or a large body or upload from someone allowed to send it: the server reads it
  WaitHead,  // the header hasn't all arrived
  WaitBody,  // the header says a body is coming and it hasn't all arrived
  Refuse,    // answered with `status` and closed
};
// `n`: how many bytes the head was read from (at most kPeek); `available`: how many are waiting in all
Gate requestGate(const Head &h, size_t n, size_t available, const Limits &lim, int &status, size_t window = kWindow);

// What web.cpp does with the gate's answer, `elapsedMs` after the request's first bytes: serve
// it, answer a refusal, wait for the rest, or (after kRequestMs) close without a word. A request
// that hasn't all arrived is never served.
enum class Act : uint8_t { Serve, Refuse, Wait, Close };
inline Act gateAct(Gate g, uint32_t elapsedMs) {
  if (g == Gate::Parse) return Act::Serve;
  if (g == Gate::Refuse) return Act::Refuse;
  return elapsedMs < kRequestMs ? Act::Wait : Act::Close;
}

// A request whose header came in more than one packet (a controller that writes it a line at a
// time) can't be judged from the first packet. web.cpp takes what arrives off the socket and asks
// this until it is whole, then serves it itself: the server's own parser never sees it. Small
// requests only: no upload, nothing over the window. `have`: how much has been collected.
Gate heldGate(const Head &h, size_t have, int &status, size_t window = kWindow);

// A request for /api/... that reached the node by a name from the public DNS (A-50). A site on
// the internet can point its own name at a node's address after its page has loaded ("DNS
// rebinding"): the browser then treats the node as that site, and a page there could read the
// node's answers. Changes were already refused (access::originAllowed); a read sends no Origin,
// so it is refused by its Host: an address, a bare name or a local name (access::localHost) is
// needed. Other paths stay open whatever the Host: a phone's captive-portal check on the access
// point asks for a public name and must reach the redirect to the setup page. Both gates refuse
// it, with 421.
bool publicHostApi(const Head &h);

}  // namespace web_guard
}  // namespace aether
