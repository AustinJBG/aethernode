#include "web.h"

#include <ArduinoJson.h>
#include <WebServer.h>
#include <WiFi.h>
#include <uri/UriBraces.h>

#include <cmath>
#include <string>

#include "aether/version.h"
#include "web_page.gen.h"  // web/index.html, gzipped at build time

namespace aether {

namespace {

WebServer g_server(80);
WebContext g_ctx;
uint32_t g_restartAt = 0;
float g_master = 1.0f;
bool g_blackout = false;

// ---- helpers ---------------------------------------------------------------------------------

void sendJson(int code, const JsonDocument &d) {
  String out;
  serializeJson(d, out);
  g_server.sendHeader("Cache-Control", "no-store");
  g_server.send(code, "application/json", out);
}

void sendError(int code, const std::string &msg) {
  JsonDocument d;
  d["error"] = msg;
  sendJson(code, d);
}

void sendOk(bool restart = false) {
  JsonDocument d;
  d["ok"] = true;
  if (restart) d["restart"] = true;
  sendJson(200, d);
}

// Every change needs the admin password or the API token, if a password is set
bool authorised() {
  const NodeConfig &c = *g_ctx.cfg;
  if (c.adminPass.empty()) return true;
  if (!c.apiToken.empty()) {
    if (g_server.arg("token") == c.apiToken.c_str()) return true;
    if (g_server.header("Authorization") == (String("Bearer ") + c.apiToken.c_str())) return true;
  }
  if (g_server.authenticate("admin", c.adminPass.c_str())) return true;
  g_server.requestAuthentication(BASIC_AUTH, "AetherNode");
  return false;
}

// Request values: query/form args first (Companion's generic HTTP), then a JSON body
struct Params {
  JsonDocument body;
  Params() {
    const String &plain = g_server.arg("plain");
    if (plain.length()) deserializeJson(body, plain);
  }
  bool has(const char *k) const { return g_server.hasArg(k) || !body[k].isNull(); }
  double num(const char *k, double dflt) const {
    if (g_server.hasArg(k)) return g_server.arg(k).toDouble();
    JsonVariantConst v = body[k];
    if (v.is<double>()) return v.as<double>();
    if (v.is<bool>()) return v.as<bool>() ? 1 : 0;
    return dflt;
  }
  std::string str(const char *k) const {
    if (g_server.hasArg(k)) return g_server.arg(k).c_str();
    return body[k] | "";
  }
};

uint8_t clamp255(double v) { return static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : std::lround(v)); }

int32_t fadeArgMs(const Params &p) {
  if (!p.has("fade")) return -1;
  const double s = p.num("fade", 0);
  return s < 0 ? -1 : static_cast<int32_t>(std::lround((s > 600 ? 600 : s) * 1000));
}

// A light's current look, with the channels the request gives replaced
FixtureValues valuesFrom(const Params &p, uint8_t lightId) {
  FixtureValues v;
  const int i = g_ctx.node->patch().indexOfLight(lightId);
  if (i >= 0 && static_cast<size_t>(i) < g_ctx.node->merger().fixtureCount())
    v = g_ctx.node->merger().output(static_cast<size_t>(i));
  if (p.has("dim")) v.dim = clamp255(p.num("dim", 0));
  if (p.has("r")) v.r = clamp255(p.num("r", 0));
  if (p.has("g")) v.g = clamp255(p.num("g", 0));
  if (p.has("b")) v.b = clamp255(p.num("b", 0));
  if (p.has("w")) v.w = clamp255(p.num("w", 0));
  return v;
}

int pathLight() {
  const String a = g_server.pathArg(0);
  const long id = a.toInt();
  return id >= 1 && id <= 255 ? static_cast<int>(id) : -1;
}

void showChanged() { g_ctx.showStore->markDirty(millis()); }

// ---- setup -----------------------------------------------------------------------------------

void handleStatus() {
  JsonDocument d;
  const NodeConfig &c = *g_ctx.cfg;
  d["name"] = c.name;
  d["firmware"] = AETHER_FW_LABEL;
  d["mode"] = g_ctx.net->modeName();
  d["ip"] = g_ctx.net->ip().toString();
  d["ssid"] = g_ctx.net->ssid();
  d["rssi"] = g_ctx.net->rssi();
  d["uptimeS"] = millis() / 1000;
  d["heap"] = ESP.getFreeHeap();
  d["heapMin"] = ESP.getMinFreeHeap();  // lowest since boot
  d["configVersion"] = *g_ctx.configVersion;
  d["meshKeySet"] = c.hasMeshKey;
  const InputStats &in = g_ctx.node->stats();
  d["receiving"] = g_ctx.node->receiving();
  d["sacnPackets"] = in.sacnPackets;
  d["artnetPackets"] = in.artnetPackets;
  d["otherUniverse"] = in.otherUniverse;
  const DriverStatus ds = g_ctx.drv->status();
  d["btSends"] = ds.sends;
  d["btQueue"] = ds.queueDepth;
  d["master"] = g_master;
  d["blackout"] = g_blackout;

  JsonObject pb = d["playback"].to<JsonObject>();
  const int cue = g_ctx.playback->currentCue();
  pb["cue"] = cue + 1;  // 1-based, 0 = none
  pb["cues"] = g_ctx.show->cues.size();
  pb["waiting"] = g_ctx.playback->cueWaiting();
  pb["fading"] = g_ctx.playback->fading();
  if (cue >= 0 && static_cast<size_t>(cue) < g_ctx.show->cues.size()) pb["cueName"] = g_ctx.show->cues[cue].name;

  JsonObject pr = d["pairing"].to<JsonObject>();
  pr["on"] = g_ctx.pairingMode();
  pr["secondsLeft"] = g_ctx.pairingSecondsLeft();
  JsonArray bulbs = pr["bulbs"].to<JsonArray>();
  for (const SeenBulb &b : g_ctx.pairing->bulbs()) {
    if (b.gone && b.lightId == 0) continue;
    JsonObject o = bulbs.add<JsonObject>();
    o["rssi"] = b.rssi;
    o["light"] = b.lightId;
    o["pairing"] = b.pairing;
  }

  JsonArray lights = d["lights"].to<JsonArray>();
  const Patch &patch = g_ctx.node->patch();
  const Merger &m = g_ctx.node->merger();
  for (const FixtureConfig &f : c.fixtures) {
    JsonObject o = lights.add<JsonObject>();
    o["id"] = f.lightId;
    o["name"] = f.name;
    o["address"] = f.address;
    o["last"] = f.address + footprint(f.personality) - 1;
    const int i = patch.indexOfLight(f.lightId);
    if (i >= 0 && static_cast<size_t>(i) < m.fixtureCount()) {
      const size_t k = static_cast<size_t>(i);
      o["parked"] = m.parked(k);
      o["control"] = m.controller(k);
      const FixtureValues &v = m.output(k);
      JsonArray out = o["out"].to<JsonArray>();
      out.add(v.dim), out.add(v.r), out.add(v.g), out.add(v.b), out.add(v.w);
    }
  }
  sendJson(200, d);
}

void handleGetConfig() {
  g_server.sendHeader("Cache-Control", "no-store");
  g_server.send(200, "application/json", configToJson(*g_ctx.cfg, false).c_str());
}

void handlePostConfig() {
  if (!authorised()) return;
  NodeConfig next = *g_ctx.cfg;
  std::string err;
  if (!applyConfigJson(g_server.arg("plain").c_str(), next, err)) return sendError(400, err);
  const bool restart = networkChanged(*g_ctx.cfg, next);
  *g_ctx.cfg = next;
  g_ctx.configChanged();
  if (restart) {
    g_ctx.store->saveNow(next);  // before the restart, not batched
    g_restartAt = millis() + 1500;
  }
  sendOk(restart);
}

void handlePairing() {
  if (!authorised()) return;
  Params p;
  if (!g_ctx.cfg->hasMeshKey) return sendError(409, "no mesh key on this node yet");
  g_ctx.setPairingMode(p.num("on", 0) != 0);
  sendOk();
}

void handleReboot() {
  if (!authorised()) return;
  if (g_ctx.store->dirty()) g_ctx.store->saveNow(*g_ctx.cfg);
  if (g_ctx.showStore->dirty()) g_ctx.showStore->saveNow(*g_ctx.show);
  g_restartAt = millis() + 500;
  sendOk(true);
}

void handleScan() {
  const int n = WiFi.scanNetworks();  // blocks for a few seconds
  JsonDocument d;
  JsonArray a = d.to<JsonArray>();
  for (int i = 0; i < n && i < 20; i++) {
    if (WiFi.SSID(i).isEmpty()) continue;
    JsonObject o = a.add<JsonObject>();
    o["ssid"] = WiFi.SSID(i);
    o["rssi"] = WiFi.RSSI(i);
    o["open"] = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
  }
  WiFi.scanDelete();
  sendJson(200, d);
}

void handleGetToken() {
  // Shown only to someone who could change settings anyway
  if (!g_ctx.cfg->adminPass.empty() && !g_server.authenticate("admin", g_ctx.cfg->adminPass.c_str()))
    return g_server.requestAuthentication(BASIC_AUTH, "AetherNode");
  JsonDocument d;
  d["token"] = g_ctx.cfg->apiToken;
  sendJson(200, d);
}

void handleNewToken() {
  if (!g_ctx.cfg->adminPass.empty() && !g_server.authenticate("admin", g_ctx.cfg->adminPass.c_str()))
    return g_server.requestAuthentication(BASIC_AUTH, "AetherNode");
  char t[17];
  snprintf(t, sizeof(t), "%08lx%08lx", (unsigned long)esp_random(), (unsigned long)esp_random());
  g_ctx.cfg->apiToken = t;
  g_ctx.store->saveNow(*g_ctx.cfg);
  JsonDocument d;
  d["token"] = g_ctx.cfg->apiToken;
  sendJson(200, d);
}

// ---- playback --------------------------------------------------------------------------------

void handleSceneGo() {
  if (!authorised()) return;
  Params p;
  const long id = g_server.pathArg(0).toInt();
  if (!g_ctx.playback->goScene(static_cast<uint16_t>(id), fadeArgMs(p))) return sendError(404, "no such scene");
  sendOk();
}

void handleCueGo() {
  if (!authorised()) return;
  if (!g_ctx.playback->cueGo()) return sendError(409, "no next cue");
  sendOk();
}

void handleCueBack() {
  if (!authorised()) return;
  if (!g_ctx.playback->cueBack()) return sendError(409, "no previous cue");
  sendOk();
}

void handleCueGoTo() {
  if (!authorised()) return;
  const long n = g_server.pathArg(0).toInt();
  if (n < 1 || !g_ctx.playback->cueGoTo(static_cast<size_t>(n - 1))) return sendError(404, "no such cue");
  sendOk();
}

void handleFixture() {
  if (!authorised()) return;
  Params p;
  const int32_t fade = fadeArgMs(p);
  const uint32_t ms = fade < 0 ? 0 : static_cast<uint32_t>(fade);
  if (g_server.pathArg(0) == "all") {
    for (const FixtureConfig &f : g_ctx.cfg->fixtures) g_ctx.playback->setLight(f.lightId, valuesFrom(p, f.lightId), ms);
    return sendOk();
  }
  const int id = pathLight();
  if (id < 0 || !g_ctx.playback->setLight(static_cast<uint8_t>(id), valuesFrom(p, static_cast<uint8_t>(id)), ms))
    return sendError(404, "no such light");
  sendOk();
}

void handleMaster() {
  if (!authorised()) return;
  Params p;
  double v = p.num("value", 1);
  v = v < 0 ? 0 : v > 1 ? 1 : v;
  g_master = static_cast<float>(v);
  g_ctx.node->merger().setGrandMaster(static_cast<uint8_t>(std::lround(v * 255)));
  sendOk();
}

void handleBlackout() {
  if (!authorised()) return;
  Params p;
  g_blackout = p.num("on", 1) != 0;
  g_ctx.node->merger().setBlackout(g_blackout);
  sendOk();
}

void handlePark() {
  if (!authorised()) return;
  Params p;
  const int id = pathLight();
  if (id < 0 || !g_ctx.node->park(static_cast<uint8_t>(id), valuesFrom(p, static_cast<uint8_t>(id))))
    return sendError(404, "no such light");
  sendOk();
}

void handleUnpark() {
  if (!authorised()) return;
  const int id = pathLight();
  if (id < 0 || !g_ctx.node->unpark(static_cast<uint8_t>(id))) return sendError(404, "no such light");
  sendOk();
}

void handleRelease() {
  if (!authorised()) return;
  g_ctx.playback->release();
  g_ctx.node->releaseParks();
  sendOk();
}

void handleIdentify() {
  if (!authorised()) return;
  Params p;
  int id = pathLight();
  if (g_server.pathArg(0).isEmpty()) id = static_cast<int>(p.num("id", 0));
  if (id < 1 || id > 255 || !g_ctx.node->identify(static_cast<uint8_t>(id), 5000)) return sendError(404, "no such light");
  sendOk();
}

// ---- show editing ----------------------------------------------------------------------------

void handleGetShow() {
  g_server.sendHeader("Cache-Control", "no-store");
  g_server.send(200, "application/json", showToJson(*g_ctx.show).c_str());
}

void handlePostShow() {
  if (!authorised()) return;
  Show next;
  std::string err;
  if (!showFromJson(g_server.arg("plain").c_str(), next, err)) return sendError(400, err);
  *g_ctx.show = next;
  showChanged();
  sendOk();
}

void handleRecord() {
  if (!authorised()) return;
  Params p;
  const int32_t fade = fadeArgMs(p);
  const uint16_t id = g_ctx.playback->record(p.str("name"), fade < 0 ? 2000 : static_cast<uint32_t>(fade),
                                             static_cast<uint16_t>(p.num("id", 0)));
  if (!id) return sendError(409, "the show is full");
  showChanged();
  JsonDocument d;
  d["ok"] = true;
  d["id"] = id;
  sendJson(200, d);
}

void handleSceneDelete() {
  if (!authorised()) return;
  if (!g_ctx.playback->deleteScene(static_cast<uint16_t>(g_server.pathArg(0).toInt()))) return sendError(404, "no such scene");
  showChanged();
  sendOk();
}

void handlePowerUp() {
  if (!authorised()) return;
  Params p;
  const long id = static_cast<long>(p.num("scene", 0));
  if (id != 0 && !findScene(*g_ctx.show, static_cast<uint16_t>(id))) return sendError(404, "no such scene");
  g_ctx.show->powerUpScene = static_cast<uint16_t>(id);
  showChanged();
  sendOk();
}

void handleNotFound() {
  // Captive portal: in access-point mode every unknown page (a phone's connectivity check
  // included) goes to the control page
  if (g_ctx.net->apOn() && g_server.method() == HTTP_GET) {
    g_server.sendHeader("Location", String("http://") + WiFi.softAPIP().toString() + "/");
    g_server.send(302, "text/plain", "");
    return;
  }
  g_server.send(404, "text/plain", "not found");
}

}  // namespace

void Web::begin(const WebContext &ctx) {
  g_ctx = ctx;
  static const char *headers[] = {"Authorization"};
  g_server.collectHeaders(headers, 1);

  g_server.on("/", HTTP_GET, [] {
    g_server.sendHeader("Content-Encoding", "gzip");
    g_server.send_P(200, "text/html", reinterpret_cast<const char *>(kPageGz), kPageGzLen);
  });
  g_server.on("/api/status", HTTP_GET, handleStatus);
  g_server.on("/api/config", HTTP_GET, handleGetConfig);
  g_server.on("/api/config", HTTP_POST, handlePostConfig);
  g_server.on("/api/pairing", HTTP_POST, handlePairing);
  g_server.on("/api/reboot", HTTP_POST, handleReboot);
  g_server.on("/api/wifi/scan", HTTP_GET, handleScan);
  g_server.on("/api/token", HTTP_GET, handleGetToken);
  g_server.on("/api/token/new", HTTP_POST, handleNewToken);

  g_server.on(UriBraces("/api/scene/{}/go"), HTTP_POST, handleSceneGo);
  g_server.on(UriBraces("/api/scene/{}/delete"), HTTP_POST, handleSceneDelete);
  g_server.on("/api/scene/record", HTTP_POST, handleRecord);
  g_server.on("/api/cue/go", HTTP_POST, handleCueGo);
  g_server.on("/api/cue/back", HTTP_POST, handleCueBack);
  g_server.on(UriBraces("/api/cue/{}/go"), HTTP_POST, handleCueGoTo);
  g_server.on(UriBraces("/api/fixture/{}"), HTTP_POST, handleFixture);
  g_server.on("/api/master", HTTP_POST, handleMaster);
  g_server.on("/api/blackout", HTTP_POST, handleBlackout);
  g_server.on(UriBraces("/api/park/{}"), HTTP_POST, handlePark);
  g_server.on(UriBraces("/api/unpark/{}"), HTTP_POST, handleUnpark);
  g_server.on("/api/release", HTTP_POST, handleRelease);
  g_server.on("/api/identify", HTTP_POST, handleIdentify);
  g_server.on(UriBraces("/api/identify/{}"), HTTP_POST, handleIdentify);
  g_server.on("/api/show", HTTP_GET, handleGetShow);
  g_server.on("/api/show", HTTP_POST, handlePostShow);
  g_server.on("/api/powerup", HTTP_POST, handlePowerUp);
  g_server.onNotFound(handleNotFound);
  g_server.begin();
}

void Web::loop() {
  g_server.handleClient();
  if (g_restartAt && static_cast<int32_t>(millis() - g_restartAt) >= 0) ESP.restart();
}

}  // namespace aether
