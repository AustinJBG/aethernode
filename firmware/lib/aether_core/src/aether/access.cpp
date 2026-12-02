#include "access.h"

#include <cstring>

#include <cctype>
#include <cstdlib>

namespace aether {
namespace access {

Verdict decide(Level need, const Who &w) {
  if (!w.passwordSet) return need == Level::Risky && !w.ownAp ? Verdict::Locked : Verdict::Allow;
  if (w.adminOk) return Verdict::Allow;
  if (need == Level::Control && w.tokenOk) return Verdict::Allow;
  return Verdict::Login;
}

namespace {

std::string lower(std::string s) {
  for (char &c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
  return s;
}

// "http://host[:port][/...]" or "host[:port]" -> "host", lower case; "" if it isn't one
std::string hostOf(const std::string &s, bool needScheme) {
  size_t at = 0;
  if (s.compare(0, 7, "http://") == 0) at = 7;
  else if (needScheme) return "";
  size_t end = at;
  while (end < s.size() && s[end] != ':' && s[end] != '/') end++;
  return lower(s.substr(at, end - at));
}

// Exactly four numbers 0-255 with dots between
bool ipv4(const std::string &h, int out[4]) {
  size_t at = 0;
  for (int i = 0; i < 4; i++) {
    if (at >= h.size() || !isdigit(static_cast<unsigned char>(h[at]))) return false;
    int v = 0, digits = 0;
    while (at < h.size() && isdigit(static_cast<unsigned char>(h[at])) && digits < 4) v = v * 10 + (h[at++] - '0'), digits++;
    if (digits > 3 || v > 255) return false;
    out[i] = v;
    if (i < 3) {
      if (at >= h.size() || h[at] != '.') return false;
      at++;
    }
  }
  return at == h.size();
}

}  // namespace

bool privateOrigin(const std::string &origin) {
  const std::string h = hostOf(origin, true);
  if (h.empty()) return false;
  int a[4];
  if (ipv4(h, a)) return a[0] == 10 || (a[0] == 192 && a[1] == 168) || (a[0] == 172 && a[1] >= 16 && a[1] <= 31);
  // <name>.local, the name being what a node can be called
  if (h.size() <= 6 || h.compare(h.size() - 6, 6, ".local") != 0) return false;
  for (size_t i = 0; i + 6 < h.size(); i++)
    if (!isalnum(static_cast<unsigned char>(h[i])) && h[i] != '-') return false;
  return true;
}

bool localHost(const std::string &host) {
  const std::string h = hostOf(host, false);
  if (h.empty()) return false;
  int a[4];
  if (ipv4(h, a)) return true;
  for (char c : h)
    if (!isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '.') return false;
  if (h.find('.') == std::string::npos) return true;  // a bare name: the public DNS has none
  static const char *const kLocal[] = {".local", ".lan", ".home", ".home.arpa", ".internal", ".localdomain"};
  for (const char *s : kLocal) {
    const size_t n = strlen(s);
    if (h.size() > n && h.compare(h.size() - n, n, s) == 0) return true;
  }
  return false;
}

bool originAllowed(const std::string &origin, const std::string &host, bool crossNode, const How &how) {
  if (origin.empty()) return true;
  const std::string o = hostOf(origin, true);
  if (!o.empty() && o == hostOf(host, false)) return localHost(o);
  return crossNode && privateOrigin(origin) && (how.reads || how.json || how.mark);
}

std::string hostText(const std::string &s, size_t max) {
  std::string out;
  for (char c : s) {
    const char l = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    if ((l >= 'a' && l <= 'z') || (l >= '0' && l <= '9') || l == '-') out += l;
    if (out.size() >= max) break;
  }
  return out;
}

std::string plainText(const std::string &s, size_t max) {
  std::string out;
  for (char c : s) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (u < 0x20 || u == 0x7F || c == '<' || c == '>' || c == '"' || c == '\'' || c == '&' || c == '`' || c == '\\') continue;
    out += c;
    if (out.size() >= max) break;
  }
  return out;
}

std::string randomApPass(uint32_t (*rnd)()) {
  static const char kAlpha[] = "abcdefghjkmnpqrstuvwxyz23456789";  // no 0/o, 1/l/i
  std::string p;
  for (int i = 0; i < 8; i++) p += kAlpha[rnd() % (sizeof(kAlpha) - 1)];
  return p;
}

bool LoginGuard::held(uint32_t ip, uint32_t now) const {
  bool allHeld = true;
  for (const Slot &s : slots_) {
    if (live(s, now) && s.ip == ip) return s.fails >= kMaxFails;
    allHeld = allHeld && live(s, now) && s.fails >= kMaxFails;
  }
  return allHeld;
}

void LoginGuard::failed(uint32_t ip, uint32_t now) {
  Slot *use = nullptr;
  for (Slot &s : slots_)
    if (live(s, now) && s.ip == ip) use = &s;
  if (!use) {
    for (Slot &s : slots_)
      if (!use && !live(s, now)) use = &s;  // a free one
    if (!use)  // else the one heard from longest ago that isn't held
      for (Slot &s : slots_)
        if (s.fails < kMaxFails && (!use || now - s.lastMs > now - use->lastMs)) use = &s;
    if (!use) return;  // every slot held: held() holds this address too
    *use = Slot();
    use->ip = ip;
  }
  if (use->fails < 255) use->fails++;
  use->lastMs = now;
}

void LoginGuard::passed(uint32_t ip) {
  for (Slot &s : slots_)
    if (s.ip == ip) s = Slot();
}

}  // namespace access
}  // namespace aether
