// What keeps a slow or silent web client from holding the main loop (the lights stop while it
// does). Pure C++: web.cpp feeds these what has arrived and acts on the answer, without waiting.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace aether {
namespace web_guard {

// ---- the live-update (WebSocket) handshake ------------------------------------------------------
// The request header is collected as it arrives, over as many loop passes as it takes.
constexpr size_t kWsMaxHeader = 1024;  // a browser's is about 500 bytes
constexpr uint32_t kWsHandshakeMs = 600;  // from connecting to the blank line, or it's dropped

enum class Ws { More, Bad, Ready };
// Adds `n` bytes to `head`. Ready: the blank line has arrived and `key` holds the request's
// Sec-WebSocket-Key. Bad: too long, or it ended with no usable key. More: keep collecting.
Ws wsFeed(std::string &head, const char *data, size_t n, std::string &key);

// ---- HTTP requests ---------------------------------------------------------------------------------
// The server reads a request in one go, waiting (up to 5 s a gap) for whatever hasn't arrived. So
// a request is only handed to it once it's all there: the header, and a body small enough to sit
// in the socket's buffer. A page that goes away mid-request is dropped instead of waited for.
constexpr size_t kPeek = 1024;          // how much of the start web.cpp looks at
constexpr size_t kWindow = 4096;        // a request up to this size is waited for in full
constexpr uint32_t kRequestMs = 2000;   // how long, from its first bytes

enum class Gate {
  Parse,     // complete, or too big to wait for here (uploads, a large show): the server reads it
  WaitHead,  // the header hasn't all arrived
  WaitBody,  // the header says a body is coming and it hasn't all arrived
};
// `peek`: the first `n` bytes waiting on the connection (at most kPeek); `available`: how many
// bytes are waiting in all.
Gate requestGate(const char *peek, size_t n, size_t available, size_t window = kWindow);

}  // namespace web_guard
}  // namespace aether
