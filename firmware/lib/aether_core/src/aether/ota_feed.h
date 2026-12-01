// The update feed's address (the otaFeed setting). Pure C++.
//
// The feed (latest.json) is written by CI on a v* tag (.github/workflows/release.yml,
// scripts/ota_feed.py) and served from the project's GitHub Pages site. The page reads it, checks
// the board's file against its size and sha256 and uploads it to the node (web/ota.js, 0.26.0);
// until then each node downloaded it itself over HTTPS, which took about 13% of the flash (O-04).
#pragma once

#include <string>

namespace aether {
namespace ota_feed {

// True for an https:// URL with a host, up to 255 characters
bool validUrl(const std::string &url);

}  // namespace ota_feed
}  // namespace aether
