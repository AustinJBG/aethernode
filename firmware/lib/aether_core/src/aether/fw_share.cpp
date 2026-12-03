#include "fw_share.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>

namespace aether {
namespace fw_share {

namespace {
// A number of up to 5 digits at s[i], moving i past it; -1 if there's none
int number(const std::string &s, size_t &i) {
  size_t n = 0;
  long v = 0;
  while (i < s.size() && isdigit(static_cast<unsigned char>(s[i])) && n < 5) v = v * 10 + (s[i++] - '0'), n++;
  return n ? static_cast<int>(v) : -1;
}

std::string lower(std::string s) {
  for (char &c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
  return s;
}

std::string trim(const std::string &s) {
  size_t a = 0, b = s.size();
  while (a < b && (s[a] == ' ' || s[a] == '\t')) a++;
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) b--;
  return s.substr(a, b - a);
}
}  // namespace

Version parseVersion(const std::string &label) {
  Version v;
  size_t i = 0;
  if (i < label.size() && (label[i] == 'v' || label[i] == 'V')) i++;
  const int a = number(label, i);
  if (a < 0 || i >= label.size() || label[i++] != '.') return v;
  const int b = number(label, i);
  if (b < 0 || i >= label.size() || label[i++] != '.') return v;
  const int c = number(label, i);
  if (c < 0 || (i < label.size() && label[i] != ' ')) return v;
  v.major = a, v.minor = b, v.patch = c, v.ok = true;
  return v;
}

int compare(const std::string &a, const std::string &b) {
  const Version x = parseVersion(a), y = parseVersion(b);
  if (!x.ok || !y.ok) return (x.ok ? 1 : 0) - (y.ok ? 1 : 0);
  if (x.major != y.major) return x.major < y.major ? -1 : 1;
  if (x.minor != y.minor) return x.minor < y.minor ? -1 : 1;
  if (x.patch != y.patch) return x.patch < y.patch ? -1 : 1;
  return 0;
}

std::string refuse(const std::string &ourFw, const std::string &ourBoard, const std::string &theirFw,
                   const std::string &theirBoard) {
  if (theirBoard.empty()) return "the other node didn't say which board its firmware is for";
  if (theirBoard != ourBoard)
    return "that firmware is for the " + theirBoard + " board, and this node is a " + ourBoard;
  if (!parseVersion(theirFw).ok) return "the other node's version (" + theirFw + ") can't be read";
  if (compare(theirFw, ourFw) <= 0) return "this node has " + ourFw + " already, and that is " + theirFw;
  return "";
}

Plan plan(const std::string &selfFw, const std::string &selfBoard, const std::vector<Node> &nodes) {
  Plan p;
  for (const Node &n : nodes) {
    std::string why;
    if (n.clash) why = "two devices answer as it";
    else if (!privateIpv4(n.ip)) why = "no address on this network";
    else if (n.board != selfBoard) why = "built for the " + (n.board.empty() ? std::string("other") : n.board) + " board";
    else if (!parseVersion(n.fw).ok) why = "its version can't be read";
    else if (compare(n.fw, selfFw) == 0) why = "up to date";
    else if (compare(n.fw, selfFw) > 0) why = "newer (" + n.fw + ")";
    else if (n.trial) why = "still checking its last update: try again in a minute";
    if (why.empty()) p.steps.push_back(n);
    else p.skipped.push_back(Skip{n.name, why});
  }
  std::stable_sort(p.steps.begin(), p.steps.end(), [](const Node &a, const Node &b) {
    if (a.leader != b.leader) return !a.leader;  // the leader last
    return a.name < b.name;
  });
  return p;
}

bool privateIpv4(const std::string &ip) {
  int o[4];
  size_t i = 0;
  for (int k = 0; k < 4; k++) {
    if (k && (i >= ip.size() || ip[i++] != '.')) return false;
    const size_t at = i;
    o[k] = number(ip, i);
    if (o[k] < 0 || o[k] > 255 || i - at > 3 || (i - at > 1 && ip[at] == '0')) return false;
  }
  if (i != ip.size()) return false;
  return o[0] == 10 || (o[0] == 172 && o[1] >= 16 && o[1] <= 31) || (o[0] == 192 && o[1] == 168) ||
         (o[0] == 169 && o[1] == 254);
}

const std::string &Ticket::issue(const uint8_t random[16], uint32_t nowMs) {
  static const char *const kHex = "0123456789abcdef";
  value_.assign(32, '0');
  for (int i = 0; i < 16; i++) value_[2 * i] = kHex[random[i] >> 4], value_[2 * i + 1] = kHex[random[i] & 15];
  at_ = nowMs;
  return value_;
}

bool Ticket::check(const std::string &t, uint32_t nowMs) const {
  if (value_.size() != 32 || t.size() != value_.size() || nowMs - at_ >= kTicketMs) return false;
  uint8_t diff = 0;
  for (size_t i = 0; i < t.size(); i++) diff |= static_cast<uint8_t>(t[i] ^ value_[i]);
  return diff == 0;
}

bool parseHead(const std::string &text, Head &h) {
  h = Head();
  size_t eol = text.find('\n');
  const std::string first = trim(text.substr(0, eol));
  if (first.compare(0, 5, "HTTP/") != 0) return false;
  const size_t sp = first.find(' ');
  if (sp == std::string::npos) return false;
  size_t i = sp + 1;
  const int st = number(first, i);
  if (st < 100 || st > 599) return false;
  h.status = st;
  while (eol != std::string::npos) {
    const size_t start = eol + 1;
    eol = text.find('\n', start);
    const std::string line = trim(text.substr(start, eol == std::string::npos ? std::string::npos : eol - start));
    if (line.empty()) break;
    const size_t colon = line.find(':');
    if (colon == std::string::npos) continue;
    const std::string key = lower(trim(line.substr(0, colon))), value = trim(line.substr(colon + 1));
    if (key == "content-length") {
      char *end = nullptr;
      const long n = strtol(value.c_str(), &end, 10);
      if (end && !*end && n >= 0 && !value.empty()) h.length = n;
    } else if (key == "x-aethernode-version") {
      h.fw = value;
    } else if (key == "x-aethernode-board") {
      h.board = value;
    } else if (key == "x-aethernode-md5") {
      const bool hex = value.size() == 32 && std::all_of(value.begin(), value.end(), [](char c) { return isxdigit(static_cast<unsigned char>(c)) != 0; });
      h.md5 = hex ? lower(value) : std::string();
    }
  }
  return true;
}

}  // namespace fw_share
}  // namespace aether
