#include "ota_feed.h"

namespace aether {
namespace ota_feed {

bool validUrl(const std::string &url) {
  const std::string p = "https://";
  if (url.size() <= p.size() || url.size() > 255 || url.compare(0, p.size(), p) != 0) return false;
  for (char c : url)
    if (c <= ' ' || c == '"' || c == '\\' || static_cast<unsigned char>(c) >= 0x7f) return false;
  const size_t hostEnd = url.find_first_of("/?#", p.size());
  return (hostEnd == std::string::npos ? url.size() : hostEnd) > p.size();
}

}  // namespace ota_feed
}  // namespace aether
