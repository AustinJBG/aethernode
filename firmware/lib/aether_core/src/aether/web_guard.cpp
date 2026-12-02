#include "web_guard.h"

#include "access.h"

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

Ws wsFeed(std::string &head, const char *data, size_t n, std::string &key, std::string *origin, std::string *host) {
  const size_t room = head.size() < kWsMaxHeader + 1 ? kWsMaxHeader + 1 - head.size() : 0;
  head.append(data, n < room ? n : room);
  size_t len = 0;
  const size_t end = headerEnd(head.data(), head.size(), len);
  if (end == std::string::npos) return head.size() > kWsMaxHeader ? Ws::Bad : Ws::More;
  key = headerValue(head.data(), end, "sec-websocket-key:");
  if (origin) *origin = headerValue(head.data(), end, "origin:");
  if (host) *host = headerValue(head.data(), end, "host:");
  // A real key is 24 characters of base64
  if (key.empty() || key.size() > 64) return Ws::Bad;
  for (char c : key)
    if (!isalnum(static_cast<unsigned char>(c)) && c != '+' && c != '/' && c != '=') return Ws::Bad;
  return Ws::Ready;
}

bool wsOriginAllowed(const std::string &origin, const std::string &host) {
  access::How how;
  how.reads = true;  // it only watches
  return access::originAllowed(origin, host, true, how);
}

namespace {

// How many lines of the header block p[0..n) start with `name` (lower case, with its colon)
int headerCount(const char *p, size_t n, const char *name) {
  const size_t nl = strlen(name);
  int count = 0;
  size_t line = 0;
  while (line < n) {
    size_t end = line;
    while (end < n && p[end] != '\n') end++;
    if (end - line >= nl) {
      bool same = true;
      for (size_t k = 0; k < nl && same; k++) same = tolower(static_cast<unsigned char>(p[line + k])) == name[k];
      if (same) count++;
    }
    line = end + 1;
  }
  return count;
}

}  // namespace

Head readHead(const char *p, size_t n) {
  Head h;
  size_t end = std::string::npos;
  for (size_t i = 0; i + 3 < n && end == std::string::npos; i++)
    if (p[i] == '\r' && p[i + 1] == '\n' && p[i + 2] == '\r' && p[i + 3] == '\n') end = i;
  if (end == std::string::npos) return h;
  h.complete = true;
  h.headLen = end + 4;
  size_t le = 0;
  while (le < end && p[le] != '\r' && p[le] != '\n') le++;
  const std::string line(p, le);
  const size_t s1 = line.find(' '), s2 = s1 == std::string::npos ? s1 : line.find(' ', s1 + 1);
  if (s1 == std::string::npos || s2 == std::string::npos || s1 == 0 || s2 == s1 + 1) return h.bad = true, h;
  h.method = line.substr(0, s1);
  const std::string target = line.substr(s1 + 1, s2 - s1 - 1);
  const size_t q = target.find('?');
  h.path = target.substr(0, q);
  if (q != std::string::npos) h.query = target.substr(q + 1);
  // The server takes the last of a header given twice: one that says "small" first and "huge"
  // (or "a form") second would get past a gate that read the first
  if (headerCount(p, end, "content-length:") > 1 || headerCount(p, end, "content-type:") > 1 ||
      headerCount(p, end, "transfer-encoding:") > 1)
    return h.bad = true, h;
  const std::string cl = headerValue(p, end, "content-length:");
  if (!cl.empty()) {
    for (char c : cl)
      if (c < '0' || c > '9') return h.bad = true, h;
    h.hasLength = true;
    h.length = cl.size() > 9 ? 999999999ul : strtoul(cl.c_str(), nullptr, 10);  // (more than any body there is)
  }
  std::string ct = headerValue(p, end, "content-type:");
  for (char &c : ct) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
  h.form = ct.compare(0, 10, "multipart/") == 0;
  h.json = ct.compare(0, 16, "application/json") == 0;
  h.encoded = ct.compare(0, 33, "application/x-www-form-urlencoded") == 0;
  h.mark = headerCount(p, end, "x-aethernode:") > 0;
  h.authorization = headerValue(p, end, "authorization:");
  h.origin = headerValue(p, end, "origin:");
  h.host = headerValue(p, end, "host:");
  return h;
}

std::vector<std::pair<std::string, std::string>> headers(const char *p, size_t headLen) {
  std::vector<std::pair<std::string, std::string>> out;
  size_t line = 0;
  bool first = true;
  while (line < headLen) {
    size_t end = line;
    while (end < headLen && p[end] != '\n') end++;
    size_t stop = end;
    while (stop > line && (p[stop - 1] == '\r' || p[stop - 1] == ' ' || p[stop - 1] == '\t')) stop--;
    if (!first && stop > line) {
      size_t colon = line;
      while (colon < stop && p[colon] != ':') colon++;
      if (colon < stop && colon > line) {
        size_t v = colon + 1;
        while (v < stop && (p[v] == ' ' || p[v] == '\t')) v++;
        out.emplace_back(std::string(p + line, colon - line), std::string(p + v, stop - v));
      }
    }
    first = false;
    line = end + 1;
  }
  return out;
}

bool publicHostApi(const Head &h) {
  return !h.host.empty() && h.path.compare(0, 5, "/api/") == 0 && !access::localHost(h.host);
}

Gate heldGate(const Head &h, size_t have, int &status, size_t window) {
  status = 0;
  if (!h.complete) return have >= window ? (status = 431, Gate::Refuse) : Gate::WaitHead;
  if (h.bad) return status = 400, Gate::Refuse;
  if (publicHostApi(h)) return status = 421, Gate::Refuse;
  if (h.form) return status = 415, Gate::Refuse;
  if (h.hasLength && h.headLen + h.length > window) return status = 413, Gate::Refuse;
  if (h.hasLength && have < h.headLen + h.length) return Gate::WaitBody;
  return Gate::Parse;
}

Gate requestGate(const Head &h, size_t n, size_t available, const Limits &lim, int &status, size_t window) {
  status = 0;
  (void)n;
  // The header isn't all in the first packet. If more is waiting, web.cpp collects it (heldGate);
  // either way it is never handed to the server unfinished.
  if (!h.complete) return Gate::WaitHead;
  if (h.bad) return status = 400, Gate::Refuse;
  if (publicHostApi(h)) return status = 421, Gate::Refuse;
  if (h.form) {
    if (!lim.form) return status = lim.denied ? lim.denied : 415, Gate::Refuse;
    return Gate::Parse;  // the firmware, from someone allowed to send it: read as it comes (web.cpp cuts off one that stalls)
  }
  if (lim.formOnly) return status = 415, Gate::Refuse;
  if (!h.hasLength || h.length == 0) return Gate::Parse;
  if (h.headLen + h.length <= window) return available >= h.headLen + h.length ? Gate::Parse : Gate::WaitBody;
  if (h.length > lim.maxBody) return status = lim.denied ? lim.denied : 413, Gate::Refuse;
  return Gate::Parse;
}

}  // namespace web_guard
}  // namespace aether
