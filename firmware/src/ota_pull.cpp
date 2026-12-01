#include "ota_pull.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <Update.h>
#include <WiFiClientSecure.h>
#include <esp_heap_caps.h>
#include <mbedtls/sha256.h>

#include <atomic>
#include <cstring>
#include <mutex>

#include "aether/ota_feed.h"
#include "aether/version.h"
#include "cluster_link.h"
#include "ota_guard.h"

// The ESP-IDF's default CA bundle (the common public roots), built into the framework's mbedtls
// library: the same roots a browser trusts, so github.com and any host with a public certificate
// work without pinning one here.
extern const uint8_t kCaBundle[] asm("_binary_x509_crt_bundle_start");

namespace aether {
namespace ota_pull {

namespace {

// Same names as main.cpp's kBoard and the PlatformIO envs; the feed lists images under them
#ifdef AETHER_ETH
const char *const kBoard = "wt32-eth01";
#else
const char *const kBoard = "esp32dev";
#endif

constexpr uint32_t kTaskStack = 10240;
constexpr uint32_t kTimeoutMs = 20000;

enum class Phase { Idle, Checking, UpToDate, Available, Downloading, Restarting, Failed };

const char *phaseName(Phase p) {
  switch (p) {
    case Phase::Checking: return "checking";
    case Phase::UpToDate: return "up-to-date";
    case Phase::Available: return "available";
    case Phase::Downloading: return "downloading";
    case Phase::Restarting: return "restarting";
    case Phase::Failed: return "failed";
    default: return "idle";
  }
}

struct State {
  Phase phase = Phase::Idle;
  std::string error;
  bool haveFeed = false;
  ota_feed::Feed feed;
  bool newer = false;
  bool byAutoCheck = false;  // what's shown came from the daily check
  uint32_t checkedAtMs = 0;
  uint32_t done = 0, total = 0;
};

Hooks g_h;
std::mutex g_mu;
State g_st;
std::atomic<bool> g_busy{false};
std::atomic<bool> g_written{false};      // a new firmware is in the other slot: restart into it
std::atomic<bool> g_autoFailed{false};
ota_feed::AutoCheck g_auto;  // when the daily check runs (aether/ota_feed.h)
bool g_autoWasOn = false;
uint32_t g_autoLookAt = 0;
uint32_t g_restartAt = 0;

struct Job {
  bool install;
  bool byAuto;
  std::string feedUrl;
  std::string wantVersion;  // install only this version ("" = whatever is newer)
};

void setPhase(Phase p, const std::string &err = "") {
  std::lock_guard<std::mutex> l(g_mu);
  g_st.phase = p;
  g_st.error = err;
}

ota_feed::Version current() {
  ota_feed::Version v;
  ota_feed::parseVersion(AETHER_FW_LABEL, v);
  return v;
}

std::string httpError(HTTPClient &http, int code) {
  if (code > 0) return "the server answered " + std::to_string(code);
  return std::string(HTTPClient::errorToString(code).c_str());
}

// A Stream that keeps what it's given, up to a limit (HTTPClient::writeToStream does the
// chunked or plain body for us)
class TextSink : public Stream {
 public:
  explicit TextSink(size_t max) : max_(max) {}
  std::string text;
  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t *b, size_t n) override {
    if (text.size() + n > max_) return 0;
    text.append(reinterpret_cast<const char *>(b), n);
    return n;
  }
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
  void flush() override {}

 private:
  size_t max_;
};

// Writes the download into the other app slot, hashing it on the way, and refuses a byte past
// the size the feed gave
class FlashSink : public Stream {
 public:
  explicit FlashSink(uint32_t expect) : expect_(expect), startMs_(millis()) {
    mbedtls_sha256_init(&sha_);
    mbedtls_sha256_starts_ret(&sha_, 0);
  }
  ~FlashSink() { mbedtls_sha256_free(&sha_); }
  uint32_t written = 0;
  std::string error;
  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t *b, size_t n) override {
    if (!error.empty()) return 0;
    if (written + n > expect_) {
      error = "the download is bigger than the feed says";
      return 0;
    }
    if (ota_feed::downloadTooSlow(startMs_, millis())) {
      error = "the download is too slow: not done after 10 minutes. The node keeps its current firmware";
      return 0;
    }
    mbedtls_sha256_update_ret(&sha_, b, n);
    if (Update.write(const_cast<uint8_t *>(b), n) != n) {
      error = Update.errorString();
      return 0;
    }
    written += n;
    if ((written & 0x3FFF) < n) {  // every 16 KB: progress, and let the idle task run
      {
        std::lock_guard<std::mutex> l(g_mu);
        g_st.done = written;
      }
      vTaskDelay(1);
    }
    return n;
  }
  void digest(uint8_t out[32]) { mbedtls_sha256_finish_ret(&sha_, out); }
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
  void flush() override {}

 private:
  uint32_t expect_;
  uint32_t startMs_;
  mbedtls_sha256_context sha_;
};

bool openGet(WiFiClientSecure &client, HTTPClient &http, const std::string &url, std::string &err) {
  client.setCACertBundle(kCaBundle);
  client.setHandshakeTimeout(kTimeoutMs / 1000);
  http.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);  // GitHub release downloads redirect
  http.setRedirectLimit(5);
  http.setTimeout(kTimeoutMs);
  http.setConnectTimeout(kTimeoutMs);
  http.setUserAgent("AetherNode/" AETHER_FW_VERSION);
  if (!http.begin(client, url.c_str())) return err = "bad address " + url, false;
  const int code = http.GET();
  if (code != HTTP_CODE_OK) {
    err = httpError(http, code);
    http.end();
    return false;
  }
  return true;
}

bool fetchFeed(const std::string &url, ota_feed::Feed &feed, std::string &err) {
  WiFiClientSecure client;
  HTTPClient http;
  if (!openGet(client, http, url, err)) return err = "couldn't read the feed: " + err, false;
  const int len = http.getSize();
  if (len > static_cast<int>(ota_feed::kMaxFeedBytes)) {
    http.end();
    return err = "the feed is too long", false;
  }
  TextSink sink(ota_feed::kMaxFeedBytes);
  const int got = http.writeToStream(&sink);
  http.end();
  if (got < 0) return err = "couldn't read the feed: " + std::string(HTTPClient::errorToString(got).c_str()), false;
  return ota_feed::parse(sink.text, feed, err);
}

bool download(const std::string &url, const ota_feed::Image &img, std::string &err) {
  WiFiClientSecure client;
  HTTPClient http;
  if (!openGet(client, http, url, err)) return err = "couldn't download the firmware: " + err, false;
  const int len = http.getSize();
  if (len >= 0 && static_cast<uint32_t>(len) != img.size) {
    http.end();
    return err = "the download is " + std::to_string(len) + " bytes, the feed says " + std::to_string(img.size), false;
  }
  if (!Update.begin(img.size, U_FLASH)) {
    http.end();
    return err = std::string("can't start the update: ") + Update.errorString(), false;
  }
  FlashSink sink(img.size);
  const int got = http.writeToStream(&sink);
  http.end();
  if (!sink.error.empty() || got < 0 || sink.written != img.size) {
    Update.abort();
    if (!sink.error.empty()) return err = sink.error, false;
    if (got < 0) return err = "download interrupted: " + std::string(HTTPClient::errorToString(got).c_str()), false;
    return err = "download ended after " + std::to_string(sink.written) + " of " + std::to_string(img.size) + " bytes", false;
  }
  uint8_t sha[32];
  sink.digest(sha);
  if (memcmp(sha, img.sha256, 32) != 0) {
    Update.abort();
    return err = "the download's sha256 doesn't match the feed (" + ota_feed::toHex(sha, 32) + ")", false;
  }
  ota_guard::startTrial();  // before the image becomes the boot image (see web.cpp's upload)
  if (!Update.end()) {
    ota_guard::clearTrial();
    return err = std::string("the firmware didn't check out: ") + Update.errorString(), false;
  }
  return true;
}

void run(Job *job) {
  std::string err;
  ota_feed::Feed feed;
  Serial.printf("UPDATE checking %s\n", job->feedUrl.c_str());
  if (!fetchFeed(job->feedUrl, feed, err)) {
    Serial.printf("WARN update check: %s\n", err.c_str());
    if (job->byAuto) g_autoFailed = true;
    return setPhase(Phase::Failed, err);
  }
  const ota_feed::Image *img = ota_feed::imageFor(feed, kBoard);
  const bool newer = img && ota_feed::compare(feed.version, current()) > 0;
  {
    std::lock_guard<std::mutex> l(g_mu);
    g_st.haveFeed = true;
    g_st.feed = feed;
    g_st.newer = newer;
    g_st.byAutoCheck = job->byAuto;
    g_st.checkedAtMs = millis();
    g_st.phase = newer ? Phase::Available : Phase::UpToDate;
    g_st.error = img ? "" : std::string("the feed has no firmware for this board (") + kBoard + ")";
  }
  Serial.printf("UPDATE feed has %s, this node runs %s%s\n", ota_feed::toString(feed.version).c_str(), AETHER_FW_LABEL,
                newer ? ": newer" : "");
  if (!job->install || !newer) return;

  if (!job->wantVersion.empty()) {
    ota_feed::Version want;
    if (!ota_feed::parseVersion(job->wantVersion, want) || ota_feed::compare(want, feed.version) != 0)
      return setPhase(Phase::Failed, "the feed now has " + ota_feed::toString(feed.version) + ", not " + job->wantVersion);
  }
  const std::string url = ota_feed::resolveUrl(job->feedUrl, img->url);
  if (url.empty()) return setPhase(Phase::Failed, "the feed's firmware address isn't https: " + img->url);
  if (!ota_feed::roomForTls(ESP.getFreeHeap(), ESP.getMaxAllocHeap(), 0))
    return setPhase(Phase::Failed, "not enough free memory to download (" + std::to_string(ESP.getFreeHeap() / 1024) + " KB free, " +
                                       std::to_string(ESP.getMaxAllocHeap() / 1024) + " KB in one piece). Restart the node and try again.");
  {
    std::lock_guard<std::mutex> l(g_mu);
    g_st.phase = Phase::Downloading;
    g_st.done = 0;
    g_st.total = img->size;
  }
  Serial.printf("UPDATE downloading %s (%u bytes)\n", url.c_str(), (unsigned)img->size);
  if (!download(url, *img, err)) {
    Serial.printf("WARN update: %s. Keeping the current firmware.\n", err.c_str());
    return setPhase(Phase::Failed, err + " (the node keeps its current firmware)");
  }
  {
    std::lock_guard<std::mutex> l(g_mu);
    g_st.done = img->size;
    g_st.phase = Phase::Restarting;
  }
  Serial.printf("UPDATE %s written and checked; restarting into it on trial\n", ota_feed::toString(feed.version).c_str());
  g_written = true;
}

void task(void *arg) {
  Job *job = static_cast<Job *>(arg);
  run(job);
  delete job;
  g_busy = false;
  vTaskDelete(nullptr);
}

// "" once started, else why not
std::string start(bool install, bool byAuto, const std::string &wantVersion) {
  if (g_written) return "already updated: restarting";
  if (g_h.cfg->otaFeed.empty()) return "no update feed is set (Setup > System)";
  if (Update.isRunning()) return "an upload is installing";
  bool expected = false;
  if (!g_busy.compare_exchange_strong(expected, true)) return "";  // already at it: watch its progress
  // The memory is checked before anything is started: a TLS handshake that runs short takes the
  // rest of the node's memory with it for seconds (it used to be tried whatever was free)
  if (!ota_feed::roomForTls(ESP.getFreeHeap(), ESP.getMaxAllocHeap(), kTaskStack)) {
    const std::string why = "not enough free memory to reach the update feed (" + std::to_string(ESP.getFreeHeap() / 1024) + " KB free, " +
                            std::to_string(ESP.getMaxAllocHeap() / 1024) + " KB in one piece). Restart the node and try again.";
    g_busy = false;
    if (byAuto) g_autoFailed = true;
    setPhase(Phase::Failed, why);
    return why;
  }
  setPhase(Phase::Checking);
  Job *job = new Job{install, byAuto, g_h.cfg->otaFeed, wantVersion};
  // Core 0 with the Wi-Fi stack, so the main loop (lights, page) keeps its core
  if (xTaskCreatePinnedToCore(task, "ota_pull", kTaskStack, job, 1, nullptr, 0) != pdPASS) {
    delete job;
    g_busy = false;
    setPhase(Phase::Failed, "couldn't start (out of memory)");
    return "couldn't start (out of memory)";
  }
  return "";
}

void statusJson(JsonDocument &d) {
  std::lock_guard<std::mutex> l(g_mu);
  d["state"] = phaseName(g_st.phase);
  d["current"] = AETHER_FW_LABEL;
  d["board"] = kBoard;
  d["feed"] = g_h.cfg->otaFeed;
  d["autoCheck"] = g_h.cfg->otaAutoCheck;
  if (!g_st.error.empty()) d["error"] = g_st.error;
  if (g_st.haveFeed) {
    JsonObject o = d["latest"].to<JsonObject>();
    o["version"] = ota_feed::toString(g_st.feed.version);
    if (!g_st.feed.date.empty()) o["date"] = g_st.feed.date;
    JsonArray n = o["notes"].to<JsonArray>();
    for (const std::string &s : g_st.feed.notes) n.add(s);
    if (const ota_feed::Image *img = ota_feed::imageFor(g_st.feed, kBoard)) o["size"] = img->size;
    d["newer"] = g_st.newer;
    d["checkedS"] = (millis() - g_st.checkedAtMs) / 1000;
    if (g_st.byAutoCheck) d["byAutoCheck"] = true;
  }
  if (g_st.phase == Phase::Downloading || g_st.phase == Phase::Restarting) {
    d["done"] = g_st.done;
    d["total"] = g_st.total;
  }
}

}  // namespace

void begin(const Hooks &h) {
  g_h = h;
  g_autoWasOn = h.cfg->otaAutoCheck;  // (already on at boot isn't switching it on)
}

bool busy() { return g_busy || g_written; }

const char *board() { return kBoard; }

void loop(uint32_t nowMs) {
  if (g_written) {
    if (!g_restartAt) {
      if (g_h.saveAll) g_h.saveAll();  // (the trial was set before the image was taken)
      g_restartAt = nowMs + 4000;  // long enough for a page on a slow link to see "restarting"
      if (!g_restartAt) g_restartAt = 1;
    } else if (static_cast<int32_t>(nowMs - g_restartAt) >= 0) {
      ESP.restart();
    }
    return;
  }
  if (g_autoFailed.exchange(false)) g_auto.failed(nowMs);
  const bool on = g_h.cfg->otaAutoCheck;
  if (on && !g_autoWasOn) g_auto.switchedOn(nowMs);
  g_autoWasOn = on;
  if (!on || g_h.cfg->otaFeed.empty() || g_busy) return;
  if (static_cast<int32_t>(nowMs - g_autoLookAt) < 0) return;
  g_autoLookAt = nowMs + 10000;  // (every 10 s is plenty)
  // In a cluster the leader checks for everyone; a member (or one still listening) doesn't
  const char *role = cluster_link::role();
  if (strcmp(role, "member") == 0 || strcmp(role, "starting") == 0) return;
  if (!g_auto.due(nowMs, g_h.localMinute ? g_h.localMinute() : -1, g_h.showActive && g_h.showActive())) return;
  if (g_h.online && !g_h.online()) return g_auto.failed(nowMs);
  g_auto.started(nowMs);
  start(false, true, "");
}

void addRoutes(WebServer &server, std::function<bool(bool)> allowed, std::function<void()> cors) {
  WebServer *s = &server;
  // CORS headers go first, so another node's page can read a 401 too (Install on every member)
  auto reply = [s](int code, const std::string &error) {
    JsonDocument d;
    if (error.empty()) d["ok"] = true;
    else d["error"] = error;
    statusJson(d);
    String out;
    serializeJson(d, out);
    s->sendHeader("Cache-Control", "no-store");
    s->send(code, "application/json", out);
  };
  server.on("/api/ota", HTTP_GET, [cors, reply] {
    cors();
    reply(200, "");
  });
  server.on("/api/ota/check", HTTP_POST, [allowed, cors, reply] {
    cors();
    if (!allowed(false)) return;
    const std::string e = start(false, false, "");
    reply(e.empty() ? 200 : 409, e);
  });
  server.on("/api/ota/install", HTTP_POST, [s, allowed, cors, reply] {
    cors();
    if (!allowed(true)) return;
    const std::string e = start(true, false, s->arg("version").c_str());
    reply(e.empty() ? 200 : 409, e);
  });
  auto options = [s, cors] {
    cors();
    s->send(204);
  };
  server.on("/api/ota", HTTP_OPTIONS, options);
  server.on("/api/ota/check", HTTP_OPTIONS, options);
  server.on("/api/ota/install", HTTP_OPTIONS, options);
}

}  // namespace ota_pull
}  // namespace aether
