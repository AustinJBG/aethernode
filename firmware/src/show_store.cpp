#include "show_store.h"

#include <LittleFS.h>

#include <string>

namespace aether {

static const char *kPath = "/show.json";
static const char *kTmp = "/show.tmp";

bool ShowStore::begin() {
  mounted_ = LittleFS.begin(true);  // true: format the partition if it isn't LittleFS yet
  return mounted_;
}

bool ShowStore::load(Show &show) {
  if (!mounted_ || !LittleFS.exists(kPath)) return false;
  File f = LittleFS.open(kPath, "r");
  if (!f) return false;
  std::string json;
  json.reserve(f.size());
  while (f.available()) {
    char buf[256];
    const size_t n = f.readBytes(buf, sizeof(buf));
    json.append(buf, n);
  }
  f.close();
  std::string err;
  return showFromJson(json, show, err);
}

bool ShowStore::saveNow(const Show &show) {
  if (!mounted_) return false;
  const std::string json = showToJson(show);
  // Write a temporary file, then rename, so a power cut mid-save never leaves half a show
  File f = LittleFS.open(kTmp, "w");
  if (!f) return false;
  const bool ok = f.write(reinterpret_cast<const uint8_t *>(json.data()), json.size()) == json.size();
  f.close();
  if (!ok) return false;
  LittleFS.remove(kPath);
  if (!LittleFS.rename(kTmp, kPath)) return false;
  dirty_ = false;
  return true;
}

void ShowStore::erase() {
  if (mounted_) LittleFS.remove(kPath);
  dirty_ = false;
}

}  // namespace aether
