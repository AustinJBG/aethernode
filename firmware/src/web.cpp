#include "web.h"

#include <ArduinoJson.h>
#include <WebServer.h>
#include <WiFi.h>

#include <string>

#include "aether/version.h"
#include "web_page.h"

namespace aether {

namespace {

WebServer g_server(80);
WebContext g_ctx;
uint32_t g_restartAt = 0;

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

// Every change needs the admin password, if one is set
bool authorised() {
  const std::string &pass = g_ctx.cfg->adminPass;
  if (pass.empty() || g_server.authenticate("admin", pass.c_str())) return true;
  g_server.requestAuthentication(BASIC_AUTH, "AetherNode");
  return false;
}

bool bodyJson(JsonDocument &d) {
  if (deserializeJson(d, g_server.arg("plain")) != DeserializationError::Ok) {
    sendError(400, "not valid JSON");
    return false;
  }
  return true;
}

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
      o["control"] = m.parked(static_cast<size_t>(i)) ? "identify" : m.controller(static_cast<size_t>(i));
      const FixtureValues &v = m.output(static_cast<size_t>(i));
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
  JsonDocument d;
  if (!bodyJson(d)) return;
  if (!g_ctx.cfg->hasMeshKey) return sendError(409, "no mesh key on this node yet");
  g_ctx.setPairingMode(d["on"] | false);
  sendOk();
}

void handleIdentify() {
  if (!authorised()) return;
  JsonDocument d;
  if (!bodyJson(d)) return;
  const int id = d["id"] | 0;
  if (id < 1 || id > 255 || !g_ctx.node->identify(static_cast<uint8_t>(id), 5000)) return sendError(404, "no such light");
  sendOk();
}

void handleReboot() {
  if (!authorised()) return;
  if (g_ctx.store->dirty()) g_ctx.store->saveNow(*g_ctx.cfg);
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

void handleNotFound() {
  // Captive portal: in access-point mode every unknown page (a phone's connectivity check
  // included) goes to the setup page
  if (g_ctx.net->apOn()) {
    g_server.sendHeader("Location", String("http://") + WiFi.softAPIP().toString() + "/");
    g_server.send(302, "text/plain", "");
    return;
  }
  g_server.send(404, "text/plain", "not found");
}

}  // namespace

void Web::begin(const WebContext &ctx) {
  g_ctx = ctx;
  g_server.on("/", HTTP_GET, [] { g_server.send_P(200, "text/html", kSetupPage); });
  g_server.on("/api/status", HTTP_GET, handleStatus);
  g_server.on("/api/config", HTTP_GET, handleGetConfig);
  g_server.on("/api/config", HTTP_POST, handlePostConfig);
  g_server.on("/api/pairing", HTTP_POST, handlePairing);
  g_server.on("/api/identify", HTTP_POST, handleIdentify);
  g_server.on("/api/reboot", HTTP_POST, handleReboot);
  g_server.on("/api/wifi/scan", HTTP_GET, handleScan);
  g_server.onNotFound(handleNotFound);
  g_server.begin();
}

void Web::loop() {
  g_server.handleClient();
  if (g_restartAt && static_cast<int32_t>(millis() - g_restartAt) >= 0) ESP.restart();
}

}  // namespace aether
