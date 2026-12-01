// Pull updates: the firmware feed a node checks (latest.json) and how versions compare. Pure C++.
//
// The feed is written by CI on a v* tag (.github/workflows/release.yml, scripts/ota_feed.py) and
// served from the project's GitHub Pages site:
//
//   {"aethernode": 1, "version": "0.17.0", "stage": "InDev", "date": "2026-11-28",
//    "notes": ["Added: pull updates", ...],
//    "boards": {"esp32dev":   {"url": "aethernode-0.17.0-esp32dev-ota.bin", "size": 1234567, "sha256": "<64 hex>"},
//               "wt32-eth01": {...}}}
//
// A bin's url may be absolute (https://...) or relative to the feed's own URL. Only https is
// accepted: the size and sha256 that guard the download are only as trustworthy as the feed.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace aether {
namespace ota_feed {

// Feed text longer than this is refused (it's a few hundred bytes plus the notes)
constexpr size_t kMaxFeedBytes = 16384;
// No app image is bigger than an app slot (1.9 MB with min_spiffs); refuse anything silly
constexpr uint32_t kMaxImageBytes = 4 * 1024 * 1024;
constexpr size_t kMaxNotes = 40;

struct Version {
  uint16_t major = 0, minor = 0, patch = 0;
  std::string stage;  // "InDev", "Alpha", "Beta", "" = a full release
};

// "0.16.0", "v0.16.0", "0.16.0 InDev". False if it isn't one.
bool parseVersion(const std::string &text, Version &out);
// <0, 0, >0. The numbers first; for the same numbers the stage, InDev < Alpha < Beta < release
// (0.11.0 InDev became 0.11.0 Alpha once). Unknown stages count as InDev.
int compare(const Version &a, const Version &b);
std::string toString(const Version &v);  // "0.16.0 InDev"

struct Image {
  std::string url;  // as written in the feed (see resolveUrl)
  uint32_t size = 0;
  uint8_t sha256[32] = {0};
};

struct Feed {
  Version version;
  std::string date;
  std::vector<std::string> notes;
  std::vector<std::pair<std::string, Image>> boards;  // board name, its image
};

// Parses and checks a feed: every board needs a url, a size of 1..kMaxImageBytes and a 64-hex
// sha256. On error `err` says what's wrong.
bool parse(const std::string &json, Feed &out, std::string &err);
// The image for this board ("esp32dev", "wt32-eth01"), or nullptr
const Image *imageFor(const Feed &f, const std::string &board);

// True for an https:// URL with a host
bool validUrl(const std::string &url);
// A bin's url from the feed against the feed's own URL: absolute as is, "/path" on the feed's
// host, else next to the feed. "" if the result isn't a valid https URL.
std::string resolveUrl(const std::string &feedUrl, const std::string &ref);

// Hex helpers (lowercase out)
std::string toHex(const uint8_t *b, size_t n);
bool parseHex(const std::string &s, uint8_t *out, size_t n);

// Whether there's the memory to talk to the feed over TLS: the handshake takes about 40 KB in all
// and needs one 16 KB piece for its receive buffer. `taskStack` is the stack of the task that will
// do it, if that hasn't been taken from the heap yet. Asked before the check and again before the
// download, so a node short of memory says so instead of failing halfway or running the loop dry.
constexpr size_t kTlsHeap = 45 * 1024;
constexpr size_t kTlsBlock = 17 * 1024;
inline bool roomForTls(size_t freeHeap, size_t largestBlock, size_t taskStack) {
  // (the task's stack may be cut from the largest block, the one the handshake needs)
  return freeHeap >= kTlsHeap + taskStack && largestBlock >= kTlsBlock + taskStack;
}

}  // namespace ota_feed
}  // namespace aether
