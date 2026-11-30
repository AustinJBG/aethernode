#include "web_guard.h"

#include <cctype>
#include <cstdlib>
#include <cstring>

namespace aether {
namespace web_guard {

namespace {

// Where the blank line that ends a header starts in p[0..n), and how long it is; npos if none
size_t headerEnd(const char *p, size_t n, size_t &len) {
  for (size_t i = 0; i + 1 < n; i++) {
    if (p[i] == '\n' && p[i + 1] == '\n') return len = 2, i;
    if (i + 3 < n && p[i] == '\r' && p[i + 1] == '\n' && p[i + 2] == '\r' && p[i + 3] == '\n') return len = 4, i;
  }
  return std::string::npos;
}

// The value of header `name` (lower case, with its colon) in the header block p[0..n): trimmed, "" if absent
std::string headerValue(const char *p, size_t n, const char *name) {
  const size_t nl = strlen(name);
  size_t line = 0;
  while (line < n) {
    size_t end = line;
    while (end < n && p[end] != '\n') end++;
    if (end - line >= nl) {
      bool same = true;
      for (size_t k = 0; k < nl && same; k++)
        same = tolower(static_cast<unsigned char>(p[line + k])) == name[k];
      if (same) {
        size_t a = line + nl, b = end;
        while (a < b && (p[a] == ' ' || p[a] == '\t')) a++;
        while (b > a && (p[b - 1] == '\r' || p[b - 1] == ' ' || p[b - 1] == '\t')) b--;
        return std::string(p + a, b - a);
      }
    }
    line = end + 1;
  }
  return "";
}

}  // namespace

Ws wsFeed(std::string &head, const char *data, size_t n, std::string &key) {
  const size_t room = head.size() < kWsMaxHeader + 1 ? kWsMaxHeader + 1 - head.size() : 0;
  head.append(data, n < room ? n : room);
  size_t len = 0;
  const size_t end = headerEnd(head.data(), head.size(), len);
  if (end == std::string::npos) return head.size() > kWsMaxHeader ? Ws::Bad : Ws::More;
  key = headerValue(head.data(), end, "sec-websocket-key:");
  // A real key is 24 characters of base64
  if (key.empty() || key.size() > 64) return Ws::Bad;
  for (char c : key)
    if (!isalnum(static_cast<unsigned char>(c)) && c != '+' && c != '/' && c != '=') return Ws::Bad;
  return Ws::Ready;
}

Gate requestGate(const char *peek, size_t n, size_t available, size_t window) {
  size_t len = 0;
  const size_t end = headerEnd(peek, n, len);
  if (end == std::string::npos) {
    // More header than can be seen from here: the server reads it as it always did
    return n >= kPeek - 24 ? Gate::Parse : Gate::WaitHead;
  }
  const size_t headLen = end + len;
  if (!headerValue(peek, end, "transfer-encoding:").empty()) return Gate::Parse;
  const std::string cl = headerValue(peek, end, "content-length:");
  if (cl.empty()) return Gate::Parse;
  char *stop = nullptr;
  const unsigned long body = strtoul(cl.c_str(), &stop, 10);
  if (stop == cl.c_str() || body == 0) return Gate::Parse;
  if (body > window || headLen + body > window) return Gate::Parse;
  return available >= headLen + body ? Gate::Parse : Gate::WaitBody;
}

}  // namespace web_guard
}  // namespace aether
