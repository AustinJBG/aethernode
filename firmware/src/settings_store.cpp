#include "settings_store.h"

#include <Arduino.h>
#include <LittleFS.h>
#include <Preferences.h>

#include <string>

namespace aether {

static const char *kNamespace = "aether";
static const char *kKey = "cfg";
static const char *kBadKey = "cfgbad";  // settings this firmware couldn't read, kept when they're replaced
// Since 0.21.0 the settings are a file beside the show: NVS (20 KB, shared with Wi-Fi calibration,
// counters and the crash record) held about 5 KB of them, some 30 lights, and every save past
// that failed (A-110). The NVS copy is kept as well while it fits, and removed when it doesn't, so
// it's never older than the file: firmware from before 0.21.0 reads it.
static const char *kFile = "/config.json";
static const char *kTmp = "/config.tmp";
static const char *kBadFile = "/config.bad";

static bool readText(const char *path, std::string &out) {
  File f = LittleFS.open(path, "r");
  if (!f) return false;
  out.clear();
  out.reserve(f.size());
  while (f.available()) {
    char buf[256];
    const size_t n = f.readBytes(buf, sizeof(buf));
    if (!n) break;
    out.append(buf, n);
  }
  f.close();
  return true;
}

// A temporary file, then a rename over the old one, so one complete copy is always there
static bool writeText(const std::string &json) {
  File f = LittleFS.open(kTmp, "w");
  if (!f) return false;
  bool ok = f.write(reinterpret_cast<const uint8_t *>(json.data()), json.size()) == json.size();
  f.close();
  if (ok && !LittleFS.rename(kTmp, kFile)) {
    LittleFS.remove(kFile);  // a filesystem that won't rename over a file
    ok = LittleFS.rename(kTmp, kFile);
  }
  return ok;
}

bool SettingsStore::mount() {
  // Never formats: that's the show store's to do on a new board (formatting here, with the settings
  // in NVS still to be read, could only lose things)
  if (!fs_) fs_ = LittleFS.begin(false);
  return fs_;
}

bool SettingsStore::load(NodeConfig &cfg, bool &corrupt) {
  corrupt = false;
  std::string json, err;
  bool fileBad = false;
  if (mount()) {
    // A save cut off between writing the new file and putting it in place
    if (!LittleFS.exists(kFile) && LittleFS.exists(kTmp)) {
      NodeConfig t;
      if (readText(kTmp, json) && applyConfigJson(json, t, err)) LittleFS.rename(kTmp, kFile);
    }
    if (LittleFS.exists(kFile)) {
      NodeConfig c;
      if (readText(kFile, json) && applyConfigJson(json, c, err)) {
        cfg = c;
        return true;
      }
      fileBad = true;
      Serial.printf("WARN the settings file can't be read (%s): trying the copy in NVS\n", err.c_str());
    }
  }

  Preferences p;
  size_t n = 0;
  if (p.begin(kNamespace, true)) {  // (no namespace yet: first boot)
    n = p.getBytesLength(kKey);
    if (n) {
      json.assign(n, '\0');
      p.getBytes(kKey, &json[0], n);
    }
    p.end();
  }
  if (n == 0) {
    if (fileBad) corrupt = unreadable_ = true;
    return false;
  }

  NodeConfig c;
  if (!applyConfigJson(json, c, err)) {
    corrupt = true;
    unreadable_ = true;
    Serial.printf("WARN stored settings can't be read (%s): kept as they are, nothing is saved over them\n", err.c_str());
    return false;
  }
  cfg = c;
  if (fs_) {
    // Into the file now (from a firmware before 0.21.0, or a file that couldn't be read, kept as
    // /config.bad). The NVS copy stays until the next save, so nothing is lost if this fails.
    if (fileBad) LittleFS.remove(kBadFile), LittleFS.rename(kFile, kBadFile);
    std::string back;
    if (writeText(json) && readText(kFile, back) && back == json) Serial.println("Settings: moved into the settings file");
    else LittleFS.remove(kFile), Serial.println("WARN settings: couldn't write the settings file; kept in NVS");
  }
  return true;
}

bool SettingsStore::saveNow(const NodeConfig &cfg) {
  if (unreadable_) return false;
  const std::string json = configToJson(cfg, true);
  bool ok = !json.empty();  // "": no memory to write them out in full, and half isn't saved
  if (ok) {
    const bool fileOk = mount() && writeText(json);
    // A file that wasn't written is removed: the next start would otherwise read old settings
    if (!fileOk && fs_) LittleFS.remove(kFile), LittleFS.remove(kTmp);
    bool nvsOk = false;
    Preferences p;
    if (p.begin(kNamespace, false)) {
      nvsOk = p.putBytes(kKey, json.data(), json.size()) == json.size();
      if (!nvsOk && fileOk) p.remove(kKey);  // too big for NVS: the file has them (and no old copy stays)
      p.end();
    }
    ok = fileOk || nvsOk;
  }
  if (ok) {
    t_.saved();
  } else {
    if (!t_.failures()) Serial.printf("WARN settings not saved (%s): trying again in 30 s\n", json.empty() ? "out of memory" : "storage full or failing");
    t_.failed(millis());
  }
  return ok;
}

void SettingsStore::acceptLoss() {
  if (!unreadable_) return;
  unreadable_ = false;
  if (mount() && LittleFS.exists(kFile)) LittleFS.remove(kBadFile), LittleFS.rename(kFile, kBadFile);
  Preferences p;
  if (!p.begin(kNamespace, false)) return;
  const size_t n = p.getBytesLength(kKey);
  if (n) {
    std::string old(n, '\0');
    p.getBytes(kKey, &old[0], n);
    p.remove(kBadKey);
    if (p.putBytes(kBadKey, old.data(), n) != n) Serial.println("WARN no room to keep a copy of the unreadable settings");
  }
  p.end();
}

void SettingsStore::erase() {
  Preferences p;
  if (p.begin(kNamespace, false)) {
    p.clear();
    p.end();
  }
  if (mount()) LittleFS.remove(kFile), LittleFS.remove(kTmp), LittleFS.remove(kBadFile);
  unreadable_ = false;
  t_.saved();
}

void SettingsStore::loop(const NodeConfig &cfg, uint32_t now, uint32_t quietMs) {
  if (!unreadable_ && t_.due(now, quietMs)) saveNow(cfg);
}

}  // namespace aether
