#include "ota_feed.h"

#include <ArduinoJson.h>

#include <cctype>
#include <cstdlib>

namespace aether {
namespace ota_feed {

namespace {

int stageRank(const std::string &s) {
  if (s.empty()) return 3;
  std::string l;
  for (char c : s) l += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  if (l == "beta") return 2;
  if (l == "alpha") return 1;
  return 0;  // InDev, or anything we don't know
}

bool readNumber(const std::string &t, size_t &i, uint16_t &out) {
  const size_t start = i;
  uint32_t v = 0;
  while (i < t.size() && std::isdigit(static_cast<unsigned char>(t[i]))) {
    v = v * 10 + static_cast<uint32_t>(t[i] - '0');
    if (v > 65535) return false;
    i++;
  }
  if (i == start) return false;
  out = static_cast<uint16_t>(v);
  return true;
}

}  // namespace

bool parseVersion(const std::string &text, Version &out) {
  size_t i = 0;
  while (i < text.size() && text[i] == ' ') i++;
  if (i < text.size() && (text[i] == 'v' || text[i] == 'V')) i++;
  Version v;
  if (!readNumber(text, i, v.major) || i >= text.size() || text[i++] != '.') return false;
  if (!readNumber(text, i, v.minor) || i >= text.size() || text[i++] != '.') return false;
  if (!readNumber(text, i, v.patch)) return false;
  if (i < text.size()) {
    if (text[i] != ' ' && text[i] != '-') return false;
    while (i < text.size() && (text[i] == ' ' || text[i] == '-')) i++;
    size_t end = text.size();
    while (end > i && text[end - 1] == ' ') end--;
    v.stage = text.substr(i, end - i);
    if (v.stage.size() > 16) return false;
    for (char c : v.stage)
      if (!std::isalnum(static_cast<unsigned char>(c))) return false;
  }
  out = v;
  return true;
}

int compare(const Version &a, const Version &b) {
  if (a.major != b.major) return a.major < b.major ? -1 : 1;
  if (a.minor != b.minor) return a.minor < b.minor ? -1 : 1;
  if (a.patch != b.patch) return a.patch < b.patch ? -1 : 1;
  const int ra = stageRank(a.stage), rb = stageRank(b.stage);
  return ra == rb ? 0 : ra < rb ? -1 : 1;
}

std::string toString(const Version &v) {
  std::string s = std::to_string(v.major) + "." + std::to_string(v.minor) + "." + std::to_string(v.patch);
  if (!v.stage.empty()) s += " " + v.stage;
  return s;
}

std::string toHex(const uint8_t *b, size_t n) {
  static const char *h = "0123456789abcdef";
  std::string s;
  s.reserve(n * 2);
  for (size_t i = 0; i < n; i++) {
    s += h[b[i] >> 4];
    s += h[b[i] & 15];
  }
  return s;
}

bool parseHex(const std::string &s, uint8_t *out, size_t n) {
  if (s.size() != n * 2) return false;
  auto nib = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  for (size_t i = 0; i < n; i++) {
    const int hi = nib(s[2 * i]), lo = nib(s[2 * i + 1]);
    if (hi < 0 || lo < 0) return false;
    out[i] = static_cast<uint8_t>(hi << 4 | lo);
  }
  return true;
}

bool validUrl(const std::string &url) {
  const std::string p = "https://";
  if (url.size() <= p.size() || url.size() > 255 || url.compare(0, p.size(), p) != 0) return false;
  for (char c : url)
    if (c <= ' ' || c == '"' || c == '\\' || static_cast<unsigned char>(c) >= 0x7f) return false;
  const size_t hostEnd = url.find_first_of("/?#", p.size());
  return (hostEnd == std::string::npos ? url.size() : hostEnd) > p.size();
}

std::string resolveUrl(const std::string &feedUrl, const std::string &ref) {
  if (ref.empty()) return "";
  if (ref.find("://") != std::string::npos) return validUrl(ref) ? ref : "";
  if (!validUrl(feedUrl)) return "";
  const size_t hostStart = 8;  // after https://
  const size_t hostEnd = feedUrl.find('/', hostStart);
  std::string out;
  if (ref[0] == '/') {
    out = feedUrl.substr(0, hostEnd == std::string::npos ? feedUrl.size() : hostEnd) + ref;
  } else {
    std::string base = feedUrl.substr(0, feedUrl.find_first_of("?#"));
    const size_t slash = base.rfind('/');
    base = slash == std::string::npos || slash < hostStart ? base + "/" : base.substr(0, slash + 1);
    out = base + ref;
  }
  return validUrl(out) ? out : "";
}

bool parse(const std::string &json, Feed &out, std::string &err) {
  if (json.size() > kMaxFeedBytes) return err = "the feed is too long", false;
  JsonDocument d;
  if (deserializeJson(d, json) != DeserializationError::Ok || !d.is<JsonObjectConst>())
    return err = "the feed isn't valid JSON", false;
  JsonObjectConst o = d.as<JsonObjectConst>();
  if (!o["aethernode"].is<int>() || o["aethernode"].as<int>() != 1)
    return err = "not an AetherNode feed (or a newer format)", false;
  Feed f;
  std::string ver = o["version"] | "";
  const std::string stage = o["stage"] | "";
  if (!stage.empty()) ver += " " + stage;
  if (!parseVersion(ver, f.version)) return err = "the feed's version isn't valid", false;
  f.date = std::string(o["date"] | "").substr(0, 32);
  JsonVariantConst notes = o["notes"];
  if (notes.is<const char *>()) {
    f.notes.push_back(std::string(notes.as<const char *>()).substr(0, 300));
  } else if (notes.is<JsonArrayConst>()) {
    for (JsonVariantConst n : notes.as<JsonArrayConst>()) {
      if (f.notes.size() >= kMaxNotes) break;
      if (n.is<const char *>()) f.notes.push_back(std::string(n.as<const char *>()).substr(0, 300));
    }
  }
  JsonObjectConst boards = o["boards"];
  if (boards.isNull() || boards.size() == 0) return err = "the feed lists no boards", false;
  for (JsonPairConst kv : boards) {
    const std::string board = kv.key().c_str();
    JsonObjectConst b = kv.value();
    if (board.empty() || board.size() > 24 || b.isNull()) return err = "the feed has a bad board entry", false;
    Image img;
    img.url = b["url"] | "";
    if (img.url.empty() || img.url.size() > 255) return err = board + ": no firmware url", false;
    if (!b["size"].is<uint32_t>()) return err = board + ": no size", false;
    img.size = b["size"].as<uint32_t>();
    if (img.size == 0 || img.size > kMaxImageBytes) return err = board + ": size out of range", false;
    if (!parseHex(b["sha256"] | "", img.sha256, 32)) return err = board + ": sha256 must be 64 hex characters", false;
    f.boards.emplace_back(board, img);
  }
  out = f;
  return true;
}

const Image *imageFor(const Feed &f, const std::string &board) {
  for (const auto &b : f.boards)
    if (b.first == board) return &b.second;
  return nullptr;
}

}  // namespace ota_feed
}  // namespace aether
