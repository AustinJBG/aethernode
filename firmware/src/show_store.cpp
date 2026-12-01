#include "show_store.h"

#include <LittleFS.h>

#include <string>

namespace aether {

static const char *kPath = "/show.json";
static const char *kTmp = "/show.tmp";
static const char *kBad = "/show.bad";

bool ShowStore::begin() {
  mounted_ = LittleFS.begin(false);
  if (!mounted_) {
    lost_ = true;
    mounted_ = LittleFS.begin(true);  // true: format the partition (a new board's isn't LittleFS yet)
  }
  return mounted_;
}

bool ShowStore::readFile(const char *path, Show &show, std::string &err) {
  File f = LittleFS.open(path, "r");
  if (!f) return err = "couldn't open it", false;
  std::string json;
  json.reserve(f.size());
  while (f.available()) {
    char buf[256];
    const size_t n = f.readBytes(buf, sizeof(buf));
    json.append(buf, n);
  }
  f.close();
  return showFromJson(json, show, err);
}

bool ShowStore::load(Show &show) {
  if (!mounted_) return false;
  std::string err;
  if (!LittleFS.exists(kPath)) {
    // A save that was cut off between writing the new file and putting it in place
    if (!LittleFS.exists(kTmp) || !readFile(kTmp, show, err)) return false;
    LittleFS.rename(kTmp, kPath);
    Serial.println("Show: finished a save that was interrupted");
    return true;
  }
  if (readFile(kPath, show, err)) return true;
  // Unreadable: left where it is for the firmware that wrote it, and not saved over until a
  // show is chosen on purpose (acceptLoss)
  unreadable_ = true;
  loadError_ = err;
  Serial.printf("WARN the stored show can't be read (%s): kept, starting with an empty show\n", err.c_str());
  return false;
}

void ShowStore::acceptLoss() {
  if (!unreadable_) return;
  unreadable_ = false;
  if (!mounted_) return;
  LittleFS.remove(kBad);
  LittleFS.rename(kPath, kBad);
}

bool ShowStore::saveNow(const Show &show) {
  if (unreadable_) return false;  // not over a show another firmware can still read
  if (!mounted_) {
    t_.failed(millis());  // counted, so the Storage line says the show isn't being saved
    return false;
  }
  const std::string json = showToJson(show);
  bool ok = !json.empty();  // "": no memory to write it out in full, and half a show isn't saved
  if (ok) {
    // A temporary file, then a rename over the old one: at every moment one complete show is on
    // the flash. (The old file used to be removed first, so a power cut just then left none.)
    File f = LittleFS.open(kTmp, "w");
    ok = static_cast<bool>(f);
    if (ok) {
      ok = f.write(reinterpret_cast<const uint8_t *>(json.data()), json.size()) == json.size();
      f.close();
    }
    if (ok && !LittleFS.rename(kTmp, kPath)) {
      LittleFS.remove(kPath);  // a filesystem that won't rename over a file
      ok = LittleFS.rename(kTmp, kPath);
    }
  }
  if (ok) {
    t_.saved();
  } else {
    if (!t_.failures()) Serial.printf("WARN show not saved (%s): trying again in 30 s\n", json.empty() ? "out of memory" : "storage full or failing");
    t_.failed(millis());
  }
  return ok;
}

void ShowStore::erase() {
  if (mounted_) LittleFS.remove(kPath), LittleFS.remove(kTmp), LittleFS.remove(kBad);
  unreadable_ = false;
  t_.saved();
}

}  // namespace aether
