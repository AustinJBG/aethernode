// Pull updates: the node checks the firmware feed (settings: otaFeed, see aether/ota_feed.h) and
// installs a newer firmware by itself, so an update doesn't need someone to upload a .bin.
//
// Checking and installing run in a background task (TLS and a 1-2 MB download take a while), so
// the lights keep running. The install streams the bin over HTTPS (the ESP-IDF CA bundle checks
// the server), counts its size and sha256 against the feed, and only then switches to it, on
// trial: ota_guard rolls back a firmware that doesn't come up healthy, exactly as after an upload.
//
// The daily check (otaAutoCheck) runs on a standalone node or a cluster's leader. It only tells
// the page; nothing installs unless someone presses Install (or Install on every member).
//
// HTTP (POSTs need the admin password, not the API token; CORS for other nodes' pages):
//   GET  /api/ota                  state, the version found, its notes, download progress
//   POST /api/ota/check            look at the feed now
//   POST /api/ota/install          check, then install if the feed has a newer version for this
//                                  board. ?version=0.17.0 installs only that version (what the
//                                  leader's page saw), so every member gets the same.
#pragma once

#include <WebServer.h>

#include <cstdint>
#include <functional>
#include <string>

#include "aether/config.h"

namespace aether {
namespace ota_pull {

struct Hooks {
  const NodeConfig *cfg;
  std::function<bool()> online;   // on a network that may reach the internet
  std::function<void()> saveAll;  // settings and show to flash, before the restart
  // For the daily check: minutes into the local day (-1 while the clock isn't set), and whether
  // a show is running (it waits for a quiet moment)
  std::function<int()> localMinute;
  std::function<bool()> showActive;
};

void begin(const Hooks &h);
// Every loop: starts the daily check, and restarts into a firmware that has been written
void loop(uint32_t nowMs);
// A check or install is running (the upload at /api/update must wait)
bool busy();
// The board name the feed lists images under
const char *board();

// `allowed` checks the request's credentials (asking for them if not given); `cors` adds the
// headers that let another node's page call us
// allowed(install): may this request check the feed (false) or install from it (true)?
void addRoutes(WebServer &server, std::function<bool(bool)> allowed, std::function<void()> cors);

}  // namespace ota_pull
}  // namespace aether
