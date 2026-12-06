#include "web.h"

#include <ArduinoJson.h>
#include <WebServer.h>
#include <base64.h>
#include <WiFi.h>
#include <Update.h>
#include <esp_ota_ops.h>
#include <esp_task_wdt.h>
#include <sys/time.h>
#include <time.h>
#include <esp_mac.h>
#include <lwip/sockets.h>
#include <mbedtls/base64.h>
#include <mbedtls/md.h>
#include <mbedtls/sha256.h>
#include <uri/UriBraces.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <new>
#include <string>

#include "aether/access.h"
#include "aether/osc.h"
#include "aether/version.h"
#include "aether/api_args.h"
#include "aether/board_marker.h"
#include "aether/capacity.h"
#include "aether/fw_share.h"
#include "aether/light_tests.h"
#include "aether/live_key.h"
#include "aether/web_guard.h"
#include "backup.h"
#include "board.h"
#include "cluster_link.h"
#include "ota_guard.h"
#include "esp32_advertiser.h"
#include "kept_show.h"
#include "sidus_mesh.h"
#include "wifi_trial.h"
#include "diag.h"
#include "web_page.gen.h"  // web/index.html, gzipped at build time

namespace aether {

namespace {

// What a request may bring, from its path and who sent it (defined with the access rules, below)
web_guard::Limits limitsFor(const web_guard::Head &h, WiFiClient &client);

// Wrong logins, per address (A-119)
access::LoginGuard g_logins;
constexpr const char *kHeldMsg = "too many wrong logins from this address: wait 30 seconds";

// The stock server behind a gate (see web_guard.h): a request is only handed to it once nothing
// in it can make the server wait. Left alone it waits inside handleClient() for the rest of a
// request, and the lights wait with it: a tablet that walked out of range mid-request froze the
// show, and one request with no login could stop or crash the node.
class GatedServer : public WebServer {
 public:
  using WebServer::WebServer;
  // A form upload is being read (the upload hook is also called for a body that isn't one, with
  // no upload behind it)
  bool inUpload() const { return static_cast<bool>(_currentUpload); }
  void handleClient() override {
    if (_currentStatus == HC_NONE) {
      _currentClient = _server.available();
      if (!_currentClient) {
        if (_nullDelay) delay(1);
        return;
      }
      _currentStatus = HC_WAIT_READ;
      _statusChange = millis();
      firstData_ = 0;
      holding_ = false;
    }
    if (_currentStatus == HC_WAIT_READ && holding_) return serveHeld(millis());
    if (_currentStatus == HC_WAIT_READ && _currentClient.connected()) {
      const int avail = _currentClient.available();
      if (avail > 0) {
        const uint32_t now = millis();
        if (!firstData_) firstData_ = now ? now : 1;
        static char peek[web_guard::kPeek];
        const int n = lwip_recv(_currentClient.fd(), peek, sizeof(peek), MSG_PEEK | MSG_DONTWAIT);
        web_guard::Gate g = web_guard::Gate::WaitHead;
        int status = 0;
        if (n > 0) {
          const web_guard::Head h = web_guard::readHead(peek, static_cast<size_t>(n));
          g = web_guard::requestGate(h, static_cast<size_t>(n), static_cast<size_t>(avail),
                                     h.complete && !h.bad ? limitsFor(h, _currentClient) : web_guard::Limits(), status);
          // A large request refused here for a wrong admin login is a guess like any other (A-119;
          // counted here, once: the gate is asked again each time more of a body arrives)
          if (g == web_guard::Gate::Refuse && status == 401 && h.authorization.compare(0, 6, "Basic ") == 0)
            g_logins.failed(_currentClient.remoteIP(), now);
        }
        if (g == web_guard::Gate::Refuse) return refuse(status, avail);
        if (g == web_guard::Gate::WaitHead && n > 0 && avail > n) {
          // More has arrived than the gate can look at (it sees the first packet): the header
          // came in pieces. It is collected and served from here (see heldGate).
          holding_ = true;
          held_.clear();
          return serveHeld(now);
        }
        if (g != web_guard::Gate::Parse) {
          if (web_guard::gateAct(g, now - firstData_) == web_guard::Act::Wait) return;  // the rest is on its way
          // Its sender has gone, or is sending a byte at a time: dropped, not waited for. (A
          // header still incomplete used to be handed to the server at this point, which then
          // waited on it.)
          return close();
        }
      }
    }
    WebServer::handleClient();
  }
  // Closes the connection being served: whatever it was still sending isn't read
  void drop() { _currentClient.stop(); }

 private:
  void close() {
    drop();
    _currentClient = WiFiClient();
    _currentStatus = HC_NONE;
    holding_ = false;
    std::string().swap(held_);
  }
  // A request being collected off the socket (its header came in more than one packet)
  void serveHeld(uint32_t now) {
    char buf[512];
    while (held_.size() <= web_guard::kWindow) {  // what has arrived, without waiting
      const int r = lwip_recv(_currentClient.fd(), buf, sizeof(buf), MSG_DONTWAIT);
      if (r <= 0) break;
      held_.append(buf, static_cast<size_t>(r));
    }
    const web_guard::Head h = web_guard::readHead(held_.data(), held_.size());
    int status = 0;
    const web_guard::Gate g = web_guard::heldGate(h, held_.size(), status);
    if (g == web_guard::Gate::Refuse) return refuse(status, 0);
    if (g != web_guard::Gate::Parse) {
      if (web_guard::gateAct(g, now - firstData_) == web_guard::Act::Close || !_currentClient.connected()) close();
      return;
    }
    static const struct {
      const char *name;
      HTTPMethod m;
    } kMethods[] = {{"GET", HTTP_GET}, {"POST", HTTP_POST}, {"OPTIONS", HTTP_OPTIONS}, {"PUT", HTTP_PUT}, {"DELETE", HTTP_DELETE}, {"HEAD", HTTP_HEAD}};
    HTTPMethod m = HTTP_ANY;
    for (const auto &k : kMethods)
      if (h.method == k.name) m = k.m;
    if (m == HTTP_ANY) return refuse(400, 0);
    // What the server's own parser would have set up, from the collected text
    _currentMethod = m;
    _currentUri = h.path.c_str();
    _currentVersion = 1;
    _chunked = false;
    _clientContentLength = h.hasLength ? static_cast<int>(h.length) : 0;
    for (int i = 0; i < _headerKeysCount; ++i) _currentHeaders[i].value = String();
    _hostHeader = h.host.c_str();
    for (const auto &kv : web_guard::headers(held_.data(), h.headLen)) _collectHeader(kv.first.c_str(), kv.second.c_str());
    const size_t bodyLen = h.hasLength ? static_cast<size_t>(h.length) : 0;
    String body;
    if (bodyLen) body = held_.substr(h.headLen, bodyLen).c_str();
    String search = h.query.c_str();
    if (h.encoded && bodyLen) search = search.length() ? search + "&" + body : body;
    _parseArguments(search);  // (leaves room for one more)
    if (!h.encoded && bodyLen) {
      RequestArgument &arg = _currentArgs[_currentArgCount++];
      arg.key = F("plain");
      arg.value = body;
    }
    std::string().swap(held_);
    RequestHandler *handler;
    for (handler = _firstHandler; handler; handler = handler->next())
      if (handler->canHandle(_currentMethod, _currentUri)) break;
    _currentHandler = handler;
    _currentClient.setTimeout(HTTP_MAX_SEND_WAIT / 1000);
    _contentLength = CONTENT_LENGTH_NOT_SET;
    _handleRequest();
    _currentClient = WiFiClient();
    _currentStatus = HC_NONE;
    _currentUpload.reset();
    _currentRaw.reset();
    holding_ = false;
  }
  std::string held_;
  bool holding_ = false;
  // Answers a request the gate won't hand over, and closes
  void refuse(int status, int waiting) {
    const char *reason = "Bad Request", *msg = "this request can't be read";
    switch (status) {
      case 401: reason = "Unauthorized", msg = "log in as admin"; break;
      case 403: reason = "Forbidden", msg = "refused: this request came from a page on another site"; break;
      case 413: reason = "Payload Too Large", msg = "too large: only the show, the settings and a restore take a large request"; break;
      case 415: reason = "Unsupported Media Type", msg = "only /api/update takes a form upload, and it takes nothing else (curl -F firmware=@file)"; break;
      case 423: reason = "Locked", msg = "locked until an admin password is set: on a node with none this only works over its own access point"; break;
      case 431: reason = "Request Header Fields Too Large", msg = "the request's header is too large"; break;
      case 421: reason = "Misdirected Request", msg = "refused: reach the node by its address or a local name"; break;
      case 429: reason = "Too Many Requests", msg = kHeldMsg; break;
    }
    char out[420];
    const int len = snprintf(out, sizeof(out),
                             "HTTP/1.1 %d %s\r\nContent-Type: application/json\r\nContent-Length: %u\r\nConnection: close\r\n\r\n{\"error\":\"%s\"}",
                             status, reason, static_cast<unsigned>(strlen(msg) + 12), msg);
    if (len > 0) _currentClient.write(reinterpret_cast<const uint8_t *>(out), static_cast<size_t>(len) < sizeof(out) ? len : sizeof(out) - 1);
    // What has arrived is taken off the socket (without waiting for more): closing with it unread
    // resets the connection, and the sender then often never sees the answer
    char junk[256];
    while (waiting > 0) {
      const int r = lwip_recv(_currentClient.fd(), junk, waiting < static_cast<int>(sizeof(junk)) ? waiting : sizeof(junk), MSG_DONTWAIT);
      if (r <= 0) break;
      waiting -= r;
    }
    close();
  }

  uint32_t firstData_ = 0;  // when the request's first bytes were seen (0 = none yet)
};

GatedServer g_server(80);
WebContext g_ctx;
uint32_t g_restartAt = 0;
// Why the last fetch of another node's firmware failed ("" = none since): in the status, for the
// page bringing the nodes up to date (0.32.0)
std::string g_pullError;
float g_master = 1.0f;
bool g_blackout = false;

// The light tests that send raw commands under a hold (aether/light_tests.h). LED test: one light
// through each kind of command, 2 s each, so you can see which LEDs a bulb has and which commands
// it obeys (raw commands: the light's white setting doesn't apply).
LightTests g_tests;
using TestKind = LightTests::Kind;

// Every test stopped and every hold ended: the page's Release, Flash's or the blink test's Stop
// (A-140: those ended the holds and left the tests sending)
void stopTests() {
  g_tests.stop(TestKind::None);
  g_ctx.node->stopIdentify();
}

// One test stopped, and only its light let go
void stopTest(TestKind k) {
  if (const uint8_t l = g_tests.stop(k)) g_ctx.node->stopIdentify(l);
}

LightCommand ledTestCommand(int step) {
  switch (step) {
    case 0: return LightCommand::color(127, 255, 0, 0);            // red
    case 1: return LightCommand::color(127, 0, 255, 0);            // green
    case 2: return LightCommand::color(127, 0, 0, 255);            // blue
    case 3: return LightCommand::white(127, 127, 0);               // warm white LEDs
    case 4: return LightCommand::white(127, 0, 127);               // cold white LEDs
    case 5: return LightCommand::white(127, 127, 127);             // both: the BR Mesh app's own white
    case 6: return LightCommand::color(127, 255, 0, 0, 127, 127);  // red with white LEDs together
    default: return LightCommand::color(127, 255, 255, 255);       // white from the RGB LEDs
  }
}

// ---- helpers ---------------------------------------------------------------------------------

// A command a cluster member passed on (see cluster_link::sendControl), run by the same handlers
// as a request: while it runs, the request's values come from here and the answer stays here.
struct ControlRequest {
  std::vector<std::pair<String, String>> args;  // the body is "plain", as WebServer has it
  std::vector<String> path;                     // the {} parts of the route
  int code = 0;
};
ControlRequest *g_control = nullptr;

String reqArg(const String &k) {
  if (!g_control) return g_server.arg(k);
  for (const auto &a : g_control->args)
    if (a.first == k) return a.second;
  return String();
}
bool reqHas(const String &k) {
  if (!g_control) return g_server.hasArg(k);
  for (const auto &a : g_control->args)
    if (a.first == k) return true;
  return false;
}
String reqPath(unsigned i) {
  if (!g_control) return g_server.pathArg(i);
  return i < g_control->path.size() ? g_control->path[i] : String();
}

// Lets another node's page (Nodes list, Update all) read our status and send us firmware:
// only pages served from a private address or a .local name
// Another node's page (a private address or a .local name): may read the answer
bool corsOrigin(const String &o) { return access::privateOrigin(o.c_str()); }

// The request being answered, kept for a stuck report (A-43). Every API handler starts with
// addCors() or allow(), so they note it.
void noteRoute() {
  const HTTPMethod m = g_server.method();
  diag::route(m == HTTP_GET ? "GET" : m == HTTP_POST ? "POST" : m == HTTP_OPTIONS ? "OPTIONS" : "", g_server.uri().c_str());
}

void addCors() {
  noteRoute();
  const String o = g_server.header("Origin");
  if (!corsOrigin(o)) return;
  g_server.sendHeader("Access-Control-Allow-Origin", o);
  g_server.sendHeader("Access-Control-Allow-Headers", "Authorization, Content-Type, X-AetherNode");
  g_server.sendHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
  g_server.sendHeader("Vary", "Origin");
}

void handleOptions() {
  addCors();
  g_server.send(204);
}

void sendJson(int code, const JsonDocument &d) {
  if (g_control) {
    g_control->code = code;
    return;
  }
  String out;
  serializeJson(d, out);
  g_server.sendHeader("Cache-Control", "no-store");
  g_server.sendHeader("X-Content-Type-Options", "nosniff");  // (a name or label in it is never read as a page)
  g_server.send(code, "application/json", out);
}

void sendError(int code, const std::string &msg) {
  JsonDocument d;
  d["error"] = msg;
  sendJson(code, d);
}

// Aputure lights being removed, waiting for their reset (see handleAputureRemove)
std::vector<uint8_t> g_removing;

const FixtureConfig *aputureLight(const NodeConfig &c, int id) {
  for (const FixtureConfig &f : c.fixtures)
    if (f.lightId == id && f.aputure) return &f;
  return nullptr;
}

void sendOk(bool restart = false) {
  JsonDocument d;
  d["ok"] = true;
  if (restart) d["restart"] = true;
  sendJson(200, d);
}

// ---- who may do what (the rules are in aether/access.h) -----------------------------------------

using access::Level;

bool tokenOk() {
  const NodeConfig &c = *g_ctx.cfg;
  if (c.apiToken.empty()) return false;
  // (compared in constant time, like the admin login: no timing to learn the token from)
  return reqArg("token").equalsConstantTime(c.apiToken.c_str()) ||
         g_server.header("Authorization").equalsConstantTime(String("Bearer ") + c.apiToken.c_str());
}

// The page's login (0.31.0): the admin password once (POST /api/login), then this, kept by the
// browser and sent as "Authorization: Bearer". Made from the password and the cluster key, so it
// works on every member of a cluster and stops working when the password changes. (The browser's
// own login pop-up came up for every light touched, and closed itself while the page polled.)
String sessionToken() {
  const NodeConfig &c = *g_ctx.cfg;
  static const char kTag[] = "aethernode session";
  uint8_t h[32];
  mbedtls_sha256_context x;
  mbedtls_sha256_init(&x);
  mbedtls_sha256_starts_ret(&x, 0);
  mbedtls_sha256_update_ret(&x, reinterpret_cast<const uint8_t *>(kTag), sizeof(kTag));
  mbedtls_sha256_update_ret(&x, reinterpret_cast<const uint8_t *>(c.adminPass.data()), c.adminPass.size());
  mbedtls_sha256_update_ret(&x, c.clusterKey, sizeof(c.clusterKey));
  mbedtls_sha256_finish_ret(&x, h);
  mbedtls_sha256_free(&x);
  char hex[33];
  for (int i = 0; i < 16; i++) snprintf(hex + 2 * i, 3, "%02x", h[i]);
  return String(hex);
}
bool sessionOk(const String &auth) {
  return !g_ctx.cfg->adminPass.empty() && auth.startsWith("Bearer ") && auth.substring(7).equalsConstantTime(sessionToken());
}

// The verdict on this request, without answering it. badOrigin: it came from another site's page.
// wrongLogin: it carried an admin login or a token, and neither was right.
access::Verdict verdict(Level need, bool crossNode, bool &badOrigin, bool *wrongLogin = nullptr) {
  const NodeConfig &c = *g_ctx.cfg;
  access::How how;
  how.reads = g_server.method() == HTTP_GET || g_server.method() == HTTP_OPTIONS || g_server.method() == HTTP_HEAD;
  how.json = g_server.header("Content-Type").startsWith("application/json");
  how.mark = g_server.hasHeader("X-AetherNode");
  badOrigin = !access::originAllowed(g_server.header("Origin").c_str(), g_server.hostHeader().c_str(), crossNode, how);
  access::Who w;
  w.passwordSet = !c.adminPass.empty();
  w.adminOk = w.passwordSet && (g_server.authenticate("admin", c.adminPass.c_str()) || sessionOk(g_server.header("Authorization")));
  w.tokenOk = tokenOk();
  w.lockControl = c.lockPage;
  if (wrongLogin) {
    const String auth = g_server.header("Authorization");
    const bool basic = w.passwordSet && auth.startsWith("Basic ");
    const bool token = g_server.hasArg("token") || auth.startsWith("Bearer ");
    *wrongLogin = (basic || token) && !w.adminOk && !w.tokenOk;
  }
  // The node's own access point: whoever is on it has its password (or is standing next to it)
  w.ownAp = g_ctx.net->apOn() && g_server.client().localIP() == WiFi.softAPIP();
  return access::decide(need, w);
}

constexpr const char *kLockedMsg =
    "Locked until an admin password is set (Setup > Security). On a node with no password, firmware, backups, resets, "
    "the cluster and the API token can only be changed over the node's own access point.";

// True if the request may go ahead; otherwise it has been answered. crossNode: a route another
// node's page calls (Update all, Locate, adding a node to a cluster).
bool allow(Level need, bool crossNode = false) {
  if (!g_control) noteRoute();
  if (g_control) {
    // Passed on by a member (which checked its own login): the show's controls, nothing else
    if (need == Level::Control) return true;
    g_control->code = 403;
    return false;
  }
  const uint32_t from = g_server.client().remoteIP();
  if (g_logins.held(from, millis())) return sendError(429, kHeldMsg), false;
  bool badOrigin = false, wrong = false;
  const access::Verdict v = verdict(need, crossNode, badOrigin, &wrong);
  // (a wrong login counts as a guess only where it was needed: a page still sending the session
  // of a changed password isn't guessing, and running the show didn't need it)
  if (wrong && v != access::Verdict::Allow) g_logins.failed(from, millis());
  else if (g_server.hasHeader("Authorization") || g_server.hasArg("token")) g_logins.passed(from);
  if (badOrigin) return sendError(403, "refused: this request came from a page on another site"), false;
  if (v == access::Verdict::Allow) return true;
  if (v == access::Verdict::Locked) return sendError(423, kLockedMsg), false;
  // (no WWW-Authenticate: the page asks for the password itself, and a browser's own pop-up for
  // it closed itself while the page polled)
  sendError(401, "log in with the admin password");
  return false;
}

// Bodies bigger than the gate's window, and the firmware form. The gate asks this before the
// server reads any of it, so the check is the handler's own, made from the header alone.
constexpr size_t kMaxShowBody = 128 * 1024, kMaxConfigBody = 48 * 1024, kMaxRestoreBody = 192 * 1024;
web_guard::Limits limitsFor(const web_guard::Head &h, WiFiClient &client) {
  web_guard::Limits lim;
  if (h.method != "POST") return lim;
  struct Big {
    const char *path;
    Level need;
    bool crossNode, form;
    size_t maxBody;
  };
  static const Big kBig[] = {
      {"/api/update", Level::Risky, true, true, 0},
      {"/api/show", Level::Admin, false, false, kMaxShowBody},
      {"/api/config", Level::Admin, false, false, kMaxConfigBody},
      {"/api/restore", Level::Risky, false, false, kMaxRestoreBody},
  };
  for (const Big &b : kBig) {
    if (h.path != b.path) continue;
    lim.formOnly = b.form;
    const uint32_t from = client.remoteIP();
    if (g_logins.held(from, millis())) {
      lim.denied = 429;
      break;
    }
    const NodeConfig &c = *g_ctx.cfg;
    access::Who w;
    w.passwordSet = !c.adminPass.empty();
    w.adminOk = w.passwordSet && ((h.authorization.size() > 6 && h.authorization.compare(0, 6, "Basic ") == 0 &&
                                   String(h.authorization.c_str() + 6).equalsConstantTime(base64::encode(String("admin:") + c.adminPass.c_str()))) ||
                                  sessionOk(String(h.authorization.c_str())));
    w.ownAp = g_ctx.net->apOn() && client.localIP() == WiFi.softAPIP();
    const access::Verdict v = access::decide(b.need, w);
    access::How how;
    how.json = h.json;
    how.mark = h.mark;
    if (!access::originAllowed(h.origin.c_str(), h.host.c_str(), b.crossNode, how)) lim.denied = 403;
    else if (v == access::Verdict::Login) lim.denied = 401;
    else if (v == access::Verdict::Locked) lim.denied = 423;
    else lim.form = b.form, lim.maxBody = b.maxBody;
  }
  return lim;
}

bool authorised() { return allow(Level::Control); }  // the API token or the admin login
bool adminOnly() { return allow(Level::Admin); }     // the admin login: the token isn't enough
bool risky(bool crossNode = false) { return allow(Level::Risky, crossNode); }

// Request values: query/form args first (Companion's generic HTTP), then a JSON body
struct Params {
  JsonDocument body;
  bool bodyBad = false;  // there's a body and it isn't JSON (cut off, say)
  Params() {
    const String &plain = reqArg("plain");
    if (plain.length() && deserializeJson(body, plain) != DeserializationError::Ok) bodyBad = true;
  }
  bool has(const char *k) const { return reqHas(k) || !body[k].isNull(); }
  // k's value, the query's before the body's: false when it's missing or isn't a number (true,
  // false, on and off count: A-85, where ?on=true read as 0)
  bool get(const char *k, double &out) const {
    if (reqHas(k)) return api_args::number(reqArg(k).c_str(), out);
    JsonVariantConst v = body[k];
    if (v.is<bool>()) return out = v.as<bool>() ? 1 : 0, true;
    if (v.is<double>()) return out = v.as<double>(), std::isfinite(out);
    if (v.is<const char *>()) return api_args::number(v.as<const char *>(), out);
    return false;
  }
  double num(const char *k, double dflt) const {
    double v;
    return get(k, v) ? v : dflt;
  }
  std::string str(const char *k) const {
    if (reqHas(k)) return reqArg(k).c_str();
    return body[k] | "";
  }
};

uint8_t clamp255(double v) { return static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : std::lround(v)); }

int32_t fadeArgMs(const Params &p) {
  if (!p.has("fade")) return -1;
  const double s = p.num("fade", 0);
  return s < 0 ? -1 : static_cast<int32_t>(std::lround((s > 600 ? 600 : s) * 1000));
}

// The look to edit: the light's local level if it has one, else what it's showing (before the
// grand master, which is applied after). The channels the request gives replace it.
FixtureValues baseLook(uint8_t lightId) {
  FixtureValues v;
  if (g_ctx.playback->target(lightId, v)) return v;
  const int i = g_ctx.node->patch().indexOfLight(lightId);
  if (i >= 0 && static_cast<size_t>(i) < g_ctx.node->merger().fixtureCount())
    v = g_ctx.node->merger().merged(static_cast<size_t>(i));
  // No colour and no white (a light nothing has set yet): open white, so intensity alone lights it
  if (!v.r && !v.g && !v.b && !v.w) v.w = 255;
  return v;
}

FixtureValues valuesFrom(const Params &p, uint8_t lightId, FixtureValues v) {
  if (p.has("dim")) v.dim = clamp255(p.num("dim", 0));
  if (p.has("r")) v.r = clamp255(p.num("r", 0));
  if (p.has("g")) v.g = clamp255(p.num("g", 0));
  if (p.has("b")) v.b = clamp255(p.num("b", 0));
  if (p.has("w")) v.w = clamp255(p.num("w", 0));
  // White's colour temperature (ct 0-255, or kelvin) and tint (gm -10..+10); 0 = the light's own
  if (p.has("ct")) v.ct = clamp255(p.num("ct", 0));
  if (p.has("kelvin")) v.ct = kelvinCt(static_cast<uint32_t>(std::max(0.0, p.num("kelvin", 0))));
  if (p.has("gm")) v.gm = tintGm(static_cast<int>(std::lround(p.num("gm", 0))));
  // The light's built-in effect (0 = none, 1-15) and its rate (0 = default, 1-255)
  if (p.has("fx")) v.setFx(static_cast<uint8_t>(std::min<long>(kFxCount, clamp255(p.num("fx", 0)))), v.fxStep());
  if (p.has("fxRate")) v.setFx(v.fxEffect(), fxStepOfRate(clamp255(p.num("fxRate", 0))));
  return v;
}

FixtureValues valuesFrom(const Params &p, uint8_t lightId) { return valuesFrom(p, lightId, baseLook(lightId)); }

const char *kindName(SourceKind k) {
  switch (k) {
    case SourceKind::Sacn: return "sacn";
    case SourceKind::ArtNet: return "artnet";
    case SourceKind::Usb: return "usb";
    case SourceKind::Playback: return "local";
    case SourceKind::Park: return "park";
    case SourceKind::Identify: return "identify";
  }
  return "";
}

void addValues(JsonObject o, const char *key, const FixtureValues &v) {
  // [dim, r, g, b, w, ct, gm, fx, fxRate] (ct and gm 0 = the light's own, fx 0 = no effect)
  JsonArray a = o[key].to<JsonArray>();
  a.add(v.dim), a.add(v.r), a.add(v.g), a.add(v.b), a.add(v.w), a.add(v.ct), a.add(v.gm), a.add(v.fxEffect()), a.add(fxRateOfStep(v.fxStep()));
}

int pathLight() {
  const String a = reqPath(0);
  const long id = a.toInt();
  return id >= 1 && id <= 255 ? static_cast<int>(id) : -1;
}

void showChanged() {
  if (!++*g_ctx.showVersion) *g_ctx.showVersion = 1;
  g_ctx.showStore->acceptLoss();  // a show made here replaces one this firmware couldn't read
  g_ctx.showStore->markDirty(millis());
  cluster_link::checkNow();
}

// A member: a request that changes the show has just gone to the leader, and the changed show
// hasn't come back yet. A whole show saved from this node's page in that gap would go out as the
// newest and undo it.
uint32_t g_showAtLeaderMs = 0, g_showAtLeaderRev = 0;
bool showAtLeader() {
  if (!g_showAtLeaderMs) return false;
  if (*g_ctx.showVersion != g_showAtLeaderRev || millis() - g_showAtLeaderMs > 10000) g_showAtLeaderMs = 0;
  return g_showAtLeaderMs != 0;
}

// ---- setup -----------------------------------------------------------------------------------

void buildStatus(JsonDocument &d) {
  const NodeConfig &c = *g_ctx.cfg;
  d["name"] = c.name;
  {
    // Built-in name: what the node is called out of the box, from its MAC. It never changes,
    // so it's the one to put on the label.
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    char b[24];
    snprintf(b, sizeof(b), "aethernode-%02x%02x", mac[4], mac[5]);
    d["builtIn"] = b;
  }
  d["firmware"] = AETHER_FW_LABEL;
  d["mode"] = g_ctx.net->modeName();
  d["ip"] = g_ctx.net->ip().toString();
  d["ssid"] = g_ctx.net->ssid();
  d["rssi"] = g_ctx.net->rssi();
  d["uptimeS"] = diag::uptimeS();
  if (const uint32_t l = g_ctx.locateSecondsLeft()) d["locateS"] = l;
  d["heap"] = ESP.getFreeHeap();
  d["heapMin"] = ESP.getMinFreeHeap();  // lowest since boot
  d["configVersion"] = *g_ctx.configVersion;
  d["showVersion"] = *g_ctx.showVersion;
  d["resetReason"] = diag::resetCode();  // 6/7 = watchdog, 32 = network stuck
  d["heapBlock"] = diag::largestBlock();  // the biggest allocation that would work now
  {
    JsonObject sf = d["stackFree"].to<JsonObject>();  // (T-23: bytes never used, to size the stacks)
    sf["loop"] = diag::loopStackFree();
    if (const int w = diag::watchStackFree(); w >= 0) sf["watch"] = w;
  }
  if (diag::memoryLow()) d["memoryLow"] = true;
  {
    // Anything wrong with what's stored, in words for the Setup page
    std::string s;
    if (g_ctx.store->unreadable())
      s = "The stored settings can't be read by this firmware. They are kept; the node is running on defaults. Install the firmware that wrote them, restore a backup, or save new settings to replace them.";
    else if (g_ctx.store->saveFailures())
      s = "Settings are not being saved (tried " + std::to_string(g_ctx.store->saveFailures()) + " times). A restart would lose the latest changes.";
    if (g_ctx.showStore->unreadable())
      s += std::string(s.empty() ? "" : " ") + "The stored show couldn't be read by this firmware (" + g_ctx.showStore->loadError() + "). It is kept; the node started with an empty show. Install the firmware that wrote it, restore a backup, or record a look to start a new show (the old one is then moved aside).";
    else if (g_ctx.showStore->saveFailures())
      s += std::string(s.empty() ? "" : " ") + "The show is not being saved (tried " + std::to_string(g_ctx.showStore->saveFailures()) + " times). A restart would lose the latest changes.";
    if (!s.empty()) d["storage"] = s;
  }
  {
    // How much of their room the settings and show take (0.32.0, aether/capacity.h): the page
    // shows it, and a change that would go past it is refused before it's made
    JsonObject r = d["room"].to<JsonObject>();
    r["settings"] = capacity::settingsBytes(*g_ctx.cfg);
    r["show"] = capacity::showBytes(*g_ctx.show);
    r["max"] = capacity::kShowMax;  // (each: capacity::kSettingsMax is the same)
  }
  if (diag::allocFails()) d["allocFails"] = diag::allocFails();
  d["restart"] = diag::restart();
  {
    // A new node: waiting to be adopted, and the code to check it by
    const adopt::NewNode &nn = cluster_link::newNode();
    if (nn.on()) {
      JsonObject a = d["adopt"].to<JsonObject>();
      a["code"] = nn.code();
      a["channel"] = nn.channel();
      if (nn.anchored()) a["heard"] = nn.heardName();
    }
  }
  if (g_ctx.net->apOn()) d["apSsid"] = g_ctx.net->apSsid(), d["apClients"] = WiFi.softAPgetStationNum();
  if (diag::crashed()) d["crashed"] = true;  // this boot followed a crash
  if (!diag::lastCrash().empty()) d["crashReport"] = true;  // the report itself: GET /api/events (A-41)
  if (diag::crashCount()) d["crashes"] = diag::crashCount();
  if (ota_guard::onTrial()) d["updateTrial"] = true;
  if (!g_pullError.empty()) d["pullError"] = g_pullError;
  if (ota_guard::rolledBack()) d["rolledBack"] = true;
  d["meshKeySet"] = c.hasMeshKey;
  if (c.adminPass.empty()) d["noPassword"] = true;  // the page says so until one is set
  else if (c.lockPage) d["locked"] = true;          // the page opens on its login
  // the access point is on the default password (see access::kDefaultApPass)
  if ((c.clusterName.empty() ? c.apPass : Net::clusterApPass(c)) == access::kDefaultApPass) d["apDefault"] = true;
  const InputStats &in = g_ctx.node->stats();
  d["receiving"] = g_ctx.node->receiving();
  d["sacnPackets"] = in.sacnPackets;
  d["artnetPackets"] = in.artnetPackets;
  d["otherUniverse"] = in.otherUniverse;
  const DriverStatus ds = g_ctx.drv->status();
  d["btSends"] = ds.sends;
  if (g_ctx.bluetoothUp && !*g_ctx.bluetoothUp) d["bluetoothOff"] = true;  // it failed to start: restart the node (A-82)
  d["btQueue"] = ds.queueDepth;
  if (const uint32_t n = Esp32Advertiser::starts) {  // (O-20: how long a message's HCI commands take)
    d["btStartUs"] = Esp32Advertiser::startUsTotal / n;
    d["btStartUsMax"] = Esp32Advertiser::startUsMax;
  }
  d["sendMs"] = c.sendMs;
  d["localPriority"] = c.localPriority;
  cluster::ShowState live;
  const bool member = cluster_link::liveState(live);  // another node runs the show: show its state
  d["master"] = member ? live.master / 255.0 : g_master;
  {
    // The submasters, effects and parks are the leader's: a member shows those (they used to be
    // this node's own: full, none and none, whatever the leader was doing)
    const bool theirs = member && live.more;
    if (member) d["leaderExtras"] = theirs;  // false: a leader from before 0.19.19 doesn't send them
    JsonArray gm = d["groupMasters"].to<JsonArray>();
    for (const GroupConfig &g : c.groups) {
      JsonObject o = gm.add<JsonObject>();
      o["id"] = g.id;
      uint8_t level = theirs ? 255 : g_ctx.node->groupMaster(g.id);
      if (theirs)
        for (const cluster::ShowState::Master &x : live.masters)
          if (x.group == g.id) level = x.level;
      o["level"] = level;
    }
    JsonArray fx = d["effects"].to<JsonArray>();
    if (theirs) {
      for (const cluster::ShowState::Fx &r : live.effects) {
        JsonObject o = fx.add<JsonObject>();
        o["id"] = r.id;
        o["type"] = effectName(static_cast<EffectType>(r.type));
        JsonArray l = o["lights"].to<JsonArray>();
        for (uint8_t id : r.lights) l.add(id);
        if (!r.lightsKnown) o["lightsCut"] = true;
        o["period"] = r.periodMs / 1000.0;
        o["size"] = r.size;
        o["spread"] = r.spread;
      }
    }
    for (const Effects::Running &r : g_ctx.node->effects().running()) {
      if (theirs) break;
      JsonObject o = fx.add<JsonObject>();
      o["id"] = r.id;
      o["type"] = effectName(r.spec.type);
      JsonArray l = o["lights"].to<JsonArray>();
      for (uint8_t id : r.spec.lights) l.add(id);
      o["period"] = r.spec.periodMs / 1000.0;
      o["size"] = r.spec.size;
      o["spread"] = r.spec.spread;
    }
  }
  d["blackout"] = member ? live.blackout : g_blackout;
  d["blinkTest"] = g_ctx.node->blinkTesting();
  if (g_tests.ledStep() >= 0) {
    JsonObject lt = d["ledTest"].to<JsonObject>();
    lt["light"] = g_tests.light(TestKind::Led);
    lt["step"] = g_tests.ledStep() + 1;
    lt["of"] = LightTests::kLedSteps;
  }

  // Who's sending: the console(s) and the node's own layers
  JsonArray srcs = d["sources"].to<JsonArray>();
  Merger::SourceView views[Merger::kMaxSources];
  const size_t nv = g_ctx.node->merger().sourceViews(views, Merger::kMaxSources);
  for (size_t i = 0; i < nv; i++) {
    JsonObject o = srcs.add<JsonObject>();
    o["name"] = views[i].name;
    o["kind"] = kindName(views[i].kind);
    o["priority"] = views[i].priority;
    o["lights"] = views[i].fixtures;
  }

  JsonObject pb = d["playback"].to<JsonObject>();
  auto cueOf = [&](uint8_t list) {
    return member && list >= 1 && list <= cluster::kMaxLists ? live.cues[list - 1] : g_ctx.playback->currentCue(list);
  };
  const int cue = cueOf(1);
  const CueList *main = findList(*g_ctx.show, 1);
  pb["cue"] = cue + 1;  // list 1: 1-based, 0 = none
  pb["cues"] = main ? main->cues.size() : 0;
  pb["waiting"] = g_ctx.playback->cueWaiting();
  pb["fading"] = g_ctx.playback->fading();
  if (main && cue >= 0 && static_cast<size_t>(cue) < main->cues.size()) pb["cueName"] = main->cues[cue].name;
  JsonArray pls = pb["lists"].to<JsonArray>();
  for (const CueList &l : g_ctx.show->lists) {
    JsonObject o = pls.add<JsonObject>();
    const int c = cueOf(l.id);
    o["id"] = l.id;
    o["name"] = l.name;
    o["cue"] = c + 1;
    o["cues"] = l.cues.size();
    o["waiting"] = g_ctx.playback->cueWaiting(l.id);
    if (c >= 0 && static_cast<size_t>(c) < l.cues.size()) o["cueName"] = l.cues[c].name;
  }

  JsonObject ck = d["clock"].to<JsonObject>();
  const time_t t = time(nullptr);
  ck["set"] = t >= 1700000000;
  if (t >= 1700000000) {
    struct tm lt;
    localtime_r(&t, &lt);
    char b[24];
    strftime(b, sizeof(b), "%Y-%m-%d %H:%M:%S", &lt);
    ck["local"] = b;
    ck["weekday"] = lt.tm_wday;
  }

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
    if (b.known && !b.pairing && !b.pairSent) o["known"] = true;  // one of the lights already: left alone
    if (b.unsure) o["unsure"] = true;  // still advertising at the end: may not have taken the key
  }
  {
    // Pairing at another member, run from here (0.38.0), and how it goes there
    char id[16];
    const cluster_link::RemotePairing &rp = cluster_link::remotePairing();
    if (rp.id) {
      JsonObject r = pr["at"].to<JsonObject>();
      snprintf(id, sizeof(id), "%012llx", (unsigned long long)rp.id);
      r["node"] = id;
      r["wanted"] = rp.wanted;
      if (rp.saidMs) {
        r["on"] = rp.said.on;
        r["secondsLeft"] = rp.said.secondsLeft;
        r["heard"] = rp.said.heard;
        r["paired"] = rp.said.paired;
        if (!rp.said.why.empty()) r["why"] = rp.said.why;
        r["ageS"] = (millis() - rp.saidMs) / 1000;
      }
    }
    if (const uint64_t from = cluster_link::pairingFrom()) {  // ours, turned on from another node's page
      snprintf(id, sizeof(id), "%012llx", (unsigned long long)from);
      pr["from"] = id;
    }
  }

  {
    std::string state = "idle", msg;
    sidus_mesh::pairStatus(state, msg);
    if (!c.clusterName.empty()) {
      const cluster::Core &k = cluster_link::core();
      char id[16];
      JsonObject cl = d["cluster"].to<JsonObject>();
      cl["name"] = c.clusterName;
      cl["channel"] = c.clusterChannel;
      cl["wifiChannel"] = cluster_link::wifiChannel();
      cl["priority"] = c.clusterPriority;
      cl["up"] = k.active();
      snprintf(id, sizeof(id), "%012llx", (unsigned long long)cluster_link::selfId());
      cl["self"] = id;
      snprintf(id, sizeof(id), "%012llx", (unsigned long long)k.leader());
      cl["leader"] = id;
      cl["version"] = k.version().counter;
      cl["synced"] = k.synced();
      cl["framesIn"] = k.framesIn();
      if (const uint32_t dr = cluster_link::framesDropped()) cl["framesDropped"] = dr;
      cl["framesOut"] = k.framesOut();
      cl["netIn"] = cluster_link::netIn();    // of those, over the network (0.36.0)
      cl["netOut"] = cluster_link::netOut();  // UDP packets sent (each frame: a broadcast + one per member)
      cl["rejected"] = k.rejected();
      // While it takes new firmware a node is out of the cluster, and what it knew of it is from
      // before the upload: a leader went on answering "leader" in the second before it
      // restarted, after another node had taken the lead. (It sent nothing as leader then.)
      cl["role"] = cluster_link::isUpdating() ? "updating" : cluster_link::role();
      cl["controlsLost"] = k.controlsLost();
      if (!k.controlResults().empty()) {
        // What the leader answered to the commands passed on from here: code 0 = no answer
        JsonArray rs = cl["results"].to<JsonArray>();
        for (const cluster::Core::ControlResult &r : k.controlResults()) {
          JsonObject o = rs.add<JsonObject>();
          o["seq"] = r.seq;
          o["code"] = r.code;
        }
      }
      const std::vector<cluster::OtherFormat> others = k.otherFormats();
      if (!others.empty()) {
        // Members on firmware this node can't talk to (another frame format)
        JsonArray of = cl["otherFirmware"].to<JsonArray>();
        for (const cluster::OtherFormat &o : others) {
          JsonObject x = of.add<JsonObject>();
          snprintf(id, sizeof(id), "%012llx", (unsigned long long)o.id);
          x["id"] = id;
          x["name"] = o.name;
          x["format"] = o.format;
        }
        if (cluster_link::yielding()) cl["yielding"] = true;  // it gives way: they have the older format
      }
      for (const cluster::Member &m : k.members())
        if (m.id == k.leader()) {
          cl["leaderName"] = m.name;
          if (m.ip) {
            char ip[16];
            snprintf(ip, sizeof(ip), "%u.%u.%u.%u", (unsigned)(m.ip >> 24), (unsigned)(m.ip >> 16 & 255),
                     (unsigned)(m.ip >> 8 & 255), (unsigned)(m.ip & 255));
            cl["leaderIp"] = ip;
          }
        }
      JsonArray ms = cl["members"].to<JsonArray>();
      const uint32_t now = millis();
      for (const cluster::Member &m : k.members()) {
        JsonObject o = ms.add<JsonObject>();
        snprintf(id, sizeof(id), "%012llx", (unsigned long long)m.id);
        o["id"] = id;
        o["name"] = m.name;
        o["priority"] = m.priority;
        o["version"] = m.version.counter;
        o["uptimeS"] = m.uptimeS;
        o["ageS"] = (now - m.lastSeenMs) / 1000;
        if (m.ip) {
          // From its sealed Hello: the address the page may send this cluster's secrets to
          char mip[16];
          snprintf(mip, sizeof(mip), "%u.%u.%u.%u", (unsigned)(m.ip >> 24), (unsigned)(m.ip >> 16 & 255), (unsigned)(m.ip >> 8 & 255),
                   (unsigned)(m.ip & 255));
          o["ip"] = mip;
        }
        if (m.health.known) {
          // How it's doing (its own report, in its Hello)
          static const char *const kLink[] = {"none", "wifi", "ethernet", "access-point"};
          o["link"] = kLink[static_cast<int>(m.health.link)];
          if (m.health.wifiRssi) o["rssi"] = m.health.wifiRssi;
          o["heapKB"] = m.health.heapKB;
          o["restart"] = diag::reasonText(m.health.resetReason);
          if (m.health.crashes) o["crashes"] = m.health.crashes;
        }
      }
      // Firmware over the cluster link (0.39.0): from this node to a member, and to this node
      auto fwJson = [&](const char *key, const cluster_link::FwTransfer &f) {
        if (f.p.state == fw_link::State::Idle) return;
        JsonObject o = cl[key].to<JsonObject>();
        snprintf(id, sizeof(id), "%012llx", (unsigned long long)f.p.peer);
        o["node"] = id;
        o["name"] = f.name;
        o["state"] = fw_link::stateName(f.p.state);
        o["fw"] = f.p.fw;
        o["size"] = f.p.size;
        o["done"] = f.p.done;
        if (!f.p.why.empty()) o["why"] = f.p.why;
        o["ageS"] = (now - (f.p.endMs ? f.p.endMs : f.p.startMs)) / 1000;  // since it ended (or started)
      };
      fwJson("fwSend", cluster_link::firmwareSending());
      fwJson("fwTake", cluster_link::firmwareTaking());
    }
    // What happened to the nodes lately: how many so far, and whether a problem is recent. The
    // list is GET /api/events, which the page asks for when the count moves (A-41: up to 24
    // sentences rode in every status, four times a second, growing it from 2.5 to 6 KB)
    {
      d["eventCount"] = cluster_link::eventCount();
      const uint32_t now = millis();
      for (const cluster_link::Event &e : cluster_link::events())
        if (e.level == 2 && now - e.atMs < 600000) d["eventProblem"] = true;
    }
    JsonObject ap = d["aputure"].to<JsonObject>();
    ap["state"] = state;
    // The Aputure sender: what it put on air, what it couldn't and why
    const SidusStats ss = g_ctx.sidus->stats();
    ap["sends"] = ss.sends;
    ap["encodeFails"] = ss.encodeFails;
    ap["radioFails"] = ss.radioFails;
    ap["keys"] = sidus_mesh::keysLoaded();
    ap["addr"] = c.sidusAddr;             // the address this node sends from
    ap["seq"] = sidus_mesh::sequence();   // of 16,777,216 for that address; then it moves to a fresh one
    ap["used"] = c.sidusUsed.size();      // addresses the cluster's nodes have sent from, of 255
    ap["radioError"] = Esp32Advertiser::lastError;
    if (const uint32_t sf = sidus_mesh::sequenceStoreFails()) ap["seqStoreFails"] = sf;  // A-138: nothing goes out
    if (const int sf = sidus_mesh::taskStackFree(); sf >= 0) ap["taskStackFree"] = sf;  // (O-02: to size it)
    if (!g_removing.empty()) {
      JsonArray rm = ap["removing"].to<JsonArray>();
      for (uint8_t id : g_removing) {
        const FixtureConfig *f = aputureLight(c, id);
        if (!f) continue;
        JsonObject o = rm.add<JsonObject>();
        o["id"] = id;
        o["state"] = sidus_mesh::resetState(f->meshAddr) == sidus_mesh::ResetState::Resetting ? "resetting" : "no answer";
      }
    }
    if (!msg.empty()) ap["msg"] = msg;
  }

  JsonArray lights = d["lights"].to<JsonArray>();
  const Patch &patch = g_ctx.node->patch();
  const Merger &m = g_ctx.node->merger();
  for (const FixtureConfig &f : c.fixtures) {
    JsonObject o = lights.add<JsonObject>();
    o["id"] = f.lightId;
    o["name"] = f.name;
    if (!f.bulb.empty()) o["bulb"] = f.bulb;
    if (f.aputure) {
      o["type"] = "aputure";
      o["meshAddr"] = f.meshAddr;
      o["kelvin"] = f.kelvin;
      o["colour"] = f.sidusRgb ? "rgb" : "hsi";
      // Its battery: read here, or by the cluster node that sends to it
      sidus::Battery b;
      uint32_t age = 0;
      bool have = sidus_mesh::battery(f.meshAddr, b, age) && age <= sidus_mesh::kBatteryFreshMs;
      cluster::LightBattery lb;
      if (have) lb.pct = b.pct, lb.cable = b.cable(), lb.minutes = b.minutes;
      else if (!c.clusterName.empty()) {
        // The freshest reading of the members' (A-125: the last one listed won, however old)
        const uint32_t now = millis();
        uint32_t at = 0;
        for (const cluster::Member &mem : cluster_link::core().members())
          for (const cluster::LightBattery &x : mem.health.batteries) {
            const uint32_t heard = mem.batteriesAtMs ? mem.batteriesAtMs : mem.lastSeenMs;
            if (x.light == f.lightId && (!have || cluster::fresherBattery(x.ageS, heard, lb.ageS, at, now)))
              lb = x, at = heard, have = true;
          }
      }
      if (have) {
        JsonObject bo = o["battery"].to<JsonObject>();
        bo["pct"] = lb.pct;
        bo["cable"] = lb.cable;
        bo["minutes"] = lb.minutes;
        if (age && age <= sidus_mesh::kBatteryFreshMs) bo["mv"] = b.mv;
      }
    }
    o["speed"] = f.speed;  // 255 = its type's default
    o["white"] = f.whiteRgb ? "rgbonly" : "auto";
    JsonArray tw = o["rgbWhite"].to<JsonArray>();
    for (uint8_t c : f.rgbWhite) tw.add(c);
    o["address"] = f.address;
    o["last"] = f.address + footprint(f.personality) - 1;
    o["personality"] = personalityName(f.personality);
    const int i = patch.indexOfLight(f.lightId);
    if (i >= 0 && static_cast<size_t>(i) < m.fixtureCount()) {
      const size_t k = static_cast<size_t>(i);
      bool parked = m.parked(k);
      if (member && live.more) {
        parked = false;
        for (uint8_t id : live.parked) parked = parked || id == f.lightId;
      }
      o["parked"] = parked;
      // Who controls it: "" (nobody: holding its last look), local, park, identify, or a
      // console (sacn/artnet, with its name)
      const bool held = m.controller(k)[0] == '\0';
      o["control"] = held ? "" : kindName(m.controllerKind(k));
      if (!held) o["source"] = m.controller(k);
      FixtureValues lv0;
      addValues(o, "out", cluster_link::liveValue(f.lightId, lv0) ? lv0 : g_ctx.node->output(k));  // what the light gets, after master
      if (const uint64_t ow = cluster_link::ownerOf(f.lightId)) {
        char oid[16];
        snprintf(oid, sizeof(oid), "%012llx", (unsigned long long)ow);
        o["sentBy"] = oid;  // the node that sends to it now
      }
      FixtureValues lv;
      if (cluster_link::liveLook(f.lightId, lv)) {
        // the show runs on the leader: its look is what Live edits here
        addValues(o, "look", lv);
        addValues(o, "local", lv);
      } else {
        addValues(o, "look", m.merged(k));  // before master
        if (g_ctx.playback->target(f.lightId, lv)) addValues(o, "local", lv);  // what Live set
      }
      if (g_ctx.playback->inProgrammer(f.lightId)) o["prog"] = true;
    }
  }
  if (const auto js = g_ctx.net->joinState(); js != net_policy::WifiJoin::State::None) {
    static const char *const kJoin[] = {"", "joining", "joined", "failed"};
    JsonObject wj = d["wifiJoin"].to<JsonObject>();
    wj["state"] = kJoin[static_cast<int>(js)];
    wj["ssid"] = g_ctx.net->joinSsid();
    if (js == net_policy::WifiJoin::State::Failed) wj["why"] = g_ctx.net->joinWhy();
    if (js == net_policy::WifiJoin::State::Joined) {
      wj["ip"] = WiFi.localIP().toString();
      wj["host"] = g_ctx.cfg->name + ".local";
      wj["closeInS"] = (g_ctx.net->joinCloseInMs() + 999) / 1000;
    }
  }
  if (wifi_trial::state() != wifi_trial::State::None) {
    static const char *const kTrial[] = {"", "trying", "joined", "reverted"};
    JsonObject wt = d["wifiTrial"].to<JsonObject>();
    wt["state"] = kTrial[static_cast<int>(wifi_trial::state())];
    wt["ssid"] = wifi_trial::ssid();
  }
  {
    JsonObject pr2 = d["programmer"].to<JsonObject>();
    pr2["count"] = member ? live.programmer : g_ctx.playback->programmerCount();
    const uint16_t ed = member ? live.editing : g_ctx.playback->editing();
    pr2["editing"] = ed;
    if (const Scene *sc = ed ? findScene(*g_ctx.show, ed) : nullptr) pr2["editingName"] = sc->name;
  }
}

void handleStatus() {
  addCors();
  JsonDocument d;
  buildStatus(d);
  sendJson(200, d);
}

// What happened lately (newest last) and the last crash's report: asked for by the page when the
// status's eventCount moves, not sent in every status (A-41)
void handleEvents() {
  addCors();
  JsonDocument d;
  JsonArray ev = d["events"].to<JsonArray>();
  const uint32_t now = millis();
  for (const cluster_link::Event &e : cluster_link::events()) {
    JsonObject o = ev.add<JsonObject>();
    o["agoS"] = (now - e.atMs) / 1000;
    if (e.at) o["at"] = e.at;
    o["level"] = e.level;
    o["text"] = e.text;
  }
  d["count"] = cluster_link::eventCount();
  if (!diag::lastCrash().empty()) d["lastCrash"] = diag::lastCrash();
  sendJson(200, d);
}

void handleGetConfig() {
  const std::string json = configToJson(*g_ctx.cfg, false);
  if (json.empty()) return sendError(503, "not enough free memory just now: try again");
  g_server.sendHeader("Cache-Control", "no-store");
  g_server.send(200, "application/json", json.c_str());
}

void handlePostConfig() {
  if (!adminOnly()) return;
  NodeConfig next = *g_ctx.cfg;
  std::string err;
  if (!applyConfigJson(reqArg("plain").c_str(), next, err)) return sendError(400, err);
  {
    // Bigger settings are taken only while they fit (0.32.0, aether/capacity.h): in a cluster they
    // go out with the show as one version
    const size_t was = capacity::settingsBytes(*g_ctx.cfg), now = capacity::settingsBytes(next);
    const size_t also = next.clusterName.empty() ? 0 : capacity::showBytes(*g_ctx.show);
    const size_t added = next.fixtures.size() > g_ctx.cfg->fixtures.size() ? next.fixtures.size() - g_ctx.cfg->fixtures.size() : 0;
    if (!capacity::mayGrow("settings", was, now, capacity::kSettingsMax, capacity::Memory{ESP.getFreeHeap(), diag::largestBlock()},
                           err, also, added * capacity::kLightRam))
      return sendError(409, err);
  }
  if (!access::adminPassOk(g_ctx.cfg->adminPass, next.adminPass))
    return sendError(400, "admin password: at least 8 characters");
  const bool restart = networkChanged(*g_ctx.cfg, next);
  *g_ctx.cfg = next;
  g_ctx.store->acceptLoss();  // settings saved from the page replace stored ones that couldn't be read
  g_ctx.configChanged();
  if (restart) {
    g_ctx.store->saveNow(next);  // before the restart, not batched
    g_restartAt = armDeadline(millis(), 1500);
  }
  sendOk(restart);
}

void handlePairing() {
  if (!adminOnly()) return;
  Params p;
  if (!g_ctx.cfg->hasMeshKey) return sendError(409, "no mesh key on this node yet");
  g_ctx.store->acceptLoss();  // lights paired now are new settings, to be kept
  // {"again": <light ID>}: pair an already-paired light's bulb again, as the same light (it was
  // reset, say). Pairing mode leaves such bulbs alone.
  if (p.has("again")) {
    const long id = p.num("again", 0);
    if (id < 1 || id > 255 || !g_ctx.pairing->pairAgain(static_cast<uint8_t>(id)))
      return sendError(409, "that light's bulb isn't being heard: power it off and on, with pairing on");
    return sendOk();
  }
  // {"node": <member ID>}: pairing at that member instead, for bulbs in its reach (0.38.0)
  const std::string node = p.str("node");
  if (!node.empty()) {
    char *end = nullptr;
    const uint64_t v = strtoull(node.c_str(), &end, 16);
    if (node.size() != 12 || !end || *end) return sendError(400, "node: the node's 12-character ID");
    if (v != cluster_link::selfId()) {
      if (!cluster_link::pairAt(v, p.num("on", 0) != 0)) return sendError(409, "that node isn't heard in the cluster now");
      return sendOk();
    }
  }
  if (const char *why = g_ctx.setPairingMode(p.num("on", 0) != 0)) return sendError(409, why);
  sendOk();
}

void handleReboot() {
  if (!adminOnly()) return;
  if (g_ctx.store->dirty()) g_ctx.store->saveNow(*g_ctx.cfg);
  if (g_ctx.showStore->dirty()) g_ctx.showStore->saveNow(*g_ctx.show);
  g_restartAt = armDeadline(millis(), 500);
  sendOk(true);
}

// Wi-Fi scan: POST /api/wifi/scan starts one in the background (admin only, at most one every
// 30 s), GET returns what it found. The scan used to run inside the GET, with no login: the
// lights stopped for the seconds it took, and any page could ask for it again and again.
constexpr uint32_t kScanEveryMs = 30000;
uint32_t g_scanAt = 0;  // when the last scan started (0 = never)

void handleScanStart() {
  if (!adminOnly()) return;
  const uint32_t now = millis();
  if (WiFi.scanComplete() != WIFI_SCAN_RUNNING && (!g_scanAt || now - g_scanAt >= kScanEveryMs)) {
    g_ctx.net->holdProbes(20000);
    WiFi.scanDelete();
    WiFi.scanNetworks(true);  // in the background: the loop carries on
    g_scanAt = now ? now : 1;
  }
  sendOk();
}

void handleScan() {
  const int n = WiFi.scanComplete();
  JsonDocument d;
  d["scanning"] = n == WIFI_SCAN_RUNNING;
  JsonArray a = d["networks"].to<JsonArray>();
  for (int i = 0; i < n && i < 20; i++) {
    if (WiFi.SSID(i).isEmpty()) continue;
    JsonObject o = a.add<JsonObject>();
    o["ssid"] = WiFi.SSID(i);
    o["rssi"] = WiFi.RSSI(i);
    o["open"] = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
  }
  sendJson(200, d);
}

// GET /api/auth: 200 if this request's login would be accepted for a change, else 401. The page
// asks before it uploads firmware, because a refused upload is cut off instead of answered.
// GET /api/auth: is this browser allowed the risky actions (or, with ?level=admin, the admin
// ones)? A page asks before it sends something large: the gate refuses a large request from
// someone not logged in without reading it, and a refusal sent that way doesn't always reach the
// browser's login prompt.
// POST /api/login {password}: the admin password, once; answers the session the page sends from
// then on (sessionToken). A wrong one counts as a guess, held off like any wrong login.
void handleLogin() {
  const uint32_t from = g_server.client().remoteIP();
  if (g_logins.held(from, millis())) return sendError(429, kHeldMsg);
  access::How how;
  how.json = g_server.header("Content-Type").startsWith("application/json");
  how.mark = g_server.hasHeader("X-AetherNode");
  if (!access::originAllowed(g_server.header("Origin").c_str(), g_server.hostHeader().c_str(), false, how))
    return sendError(403, "refused: this request came from a page on another site");
  Params p;
  if (p.bodyBad) return sendError(400, "the body is not valid JSON");
  const NodeConfig &c = *g_ctx.cfg;
  if (c.adminPass.empty()) return sendError(409, "this node has no admin password: there is nothing to log in to");
  if (!String(p.str("password").c_str()).equalsConstantTime(c.adminPass.c_str())) {
    g_logins.failed(from, millis());
    return sendError(401, "wrong password");
  }
  g_logins.passed(from);
  JsonDocument d;
  d["ok"] = true;
  d["session"] = sessionToken();
  sendJson(200, d);
}

void handleAuth() {
  addCors();
  if (reqArg("level") == "admin" ? !allow(Level::Admin, true) : !risky(true)) return;
  sendOk();
}

void handleGetToken() {
  // The token, and the access point's password with it (each board has its own since 0.19.15)
  if (!risky()) return;
  JsonDocument d;
  d["token"] = g_ctx.cfg->apiToken;
  d["apPass"] = g_ctx.cfg->clusterName.empty() ? g_ctx.cfg->apPass : Net::clusterApPass(*g_ctx.cfg);
  sendJson(200, d);
}

void handleNewToken() {
  if (!risky()) return;
  char t[17];
  snprintf(t, sizeof(t), "%08lx%08lx", (unsigned long)esp_random(), (unsigned long)esp_random());
  g_ctx.cfg->apiToken = t;
  g_ctx.store->acceptLoss();
  g_ctx.store->saveNow(*g_ctx.cfg);
  JsonDocument d;
  d["token"] = g_ctx.cfg->apiToken;
  sendJson(200, d);
}

// ---- playback --------------------------------------------------------------------------------

void handleSceneGo() {
  if (!authorised()) return;
  Params p;
  const long id = reqPath(0).toInt();
  if (!g_ctx.playback->goScene(static_cast<uint16_t>(id), fadeArgMs(p))) return sendError(404, "no such scene");
  sendOk();
}

// The cue list a request is for: /api/list/{id}/..., or ?list= on /api/cue/... (default 1)
bool cueListArg(bool inPath, uint8_t &list) {
  const long n = inPath ? reqPath(0).toInt() : static_cast<long>(Params().num("list", 1));
  if (n < 1 || n > static_cast<long>(Playback::kMaxLists) || !findList(*g_ctx.show, static_cast<uint8_t>(n))) {
    sendError(404, "no such cue list");
    return false;
  }
  list = static_cast<uint8_t>(n);
  return true;
}

void cueGo(bool inPath) {
  uint8_t l;
  if (!authorised() || !cueListArg(inPath, l)) return;
  if (!g_ctx.playback->cueGo(l)) return sendError(409, "no next cue");
  sendOk();
}

void cueBack(bool inPath) {
  uint8_t l;
  if (!authorised() || !cueListArg(inPath, l)) return;
  if (!g_ctx.playback->cueBack(l)) return sendError(409, "no previous cue");
  sendOk();
}

void cueGoTo(bool inPath) {
  uint8_t l;
  if (!authorised() || !cueListArg(inPath, l)) return;
  const long n = reqPath(inPath ? 1 : 0).toInt();
  if (n < 1 || !g_ctx.playback->cueGoTo(static_cast<size_t>(n - 1), l)) return sendError(404, "no such cue");
  sendOk();
}

// Release a scene: /api/scene/{id}/release [fade s]. Its lights fade out and are let go.
void handleSceneRelease() {
  if (!authorised()) return;
  Params p;
  const long id = reqPath(0).toInt();
  if (id < 1 || id > 999 || !g_ctx.playback->releaseScene(static_cast<uint16_t>(id), fadeArgMs(p)))
    return sendError(404, "no such scene");
  sendOk();
}

// Release a cuelist: /api/list/{id}/release, or /api/cue/release?list= (default 1) [fade s]
void cueRelease(bool inPath) {
  uint8_t l;
  if (!authorised() || !cueListArg(inPath, l)) return;
  Params p;
  if (!g_ctx.playback->releaseList(l, fadeArgMs(p))) return sendError(404, "no such cue list");
  sendOk();
}
void handleCueRelease() { cueRelease(false); }
void handleListRelease() { cueRelease(true); }

void handleCueGo() { cueGo(false); }
void handleCueBack() { cueBack(false); }
void handleCueGoTo() { cueGoTo(false); }
void handleListGo() { cueGo(true); }
void handleListBack() { cueBack(true); }
void handleListGoTo() { cueGoTo(true); }

// /api/fixture/3, /api/fixture/1,2,5 or /api/fixture/all
// A target in a path: "all", or a comma list of light IDs and groups (g<id>), e.g. "1,4,g2".
// Each light appears once. False (with a message) if any part names nothing.
bool parsePathTargets(const String &arg, std::vector<uint8_t> &ids, const char *&err) {
  ids.clear();
  auto add = [&](uint8_t id) {
    if (std::find(ids.begin(), ids.end(), id) == ids.end()) ids.push_back(id);
  };
  if (arg == "all") {
    for (const FixtureConfig &f : g_ctx.cfg->fixtures) add(f.lightId);
    return true;
  }
  int from = 0;
  while (from <= static_cast<int>(arg.length())) {
    int comma = arg.indexOf(',', from);
    if (comma < 0) comma = arg.length();
    String part = arg.substring(from, comma);
    part.trim();
    from = comma + 1;
    if (part.startsWith("g") || part.startsWith("G")) {
      const long gid = part.substring(1).toInt();
      const GroupConfig *g = gid >= 1 && gid <= 255 ? findGroup(*g_ctx.cfg, static_cast<uint8_t>(gid)) : nullptr;
      if (!g) return err = "no such group", false;
      for (uint8_t id : g->lights) add(id);
      continue;
    }
    const long id = part.toInt();
    if (id < 1 || id > 255 || g_ctx.node->patch().indexOfLight(static_cast<uint8_t>(id)) < 0) return err = "no such light", false;
    add(static_cast<uint8_t>(id));
  }
  return true;
}

void handleFixture() {
  if (!authorised()) return;
  Params p;
  const int32_t fade = fadeArgMs(p);
  const uint32_t ms = fade < 0 ? 0 : static_cast<uint32_t>(fade);
  std::vector<uint8_t> ids;
  const char *err = "";
  if (!parsePathTargets(reqPath(0), ids, err)) return sendError(404, err);
  for (uint8_t id : ids) g_ctx.playback->setLight(id, valuesFrom(p, id), ms);
  sendOk();
}

// Fires the lights' one-shot effects again (Explosion): the page's Fire button
void handleFire() {
  if (!authorised()) return;
  std::vector<uint8_t> ids;
  const char *err = "";
  if (!parsePathTargets(reqPath(0), ids, err)) return sendError(404, err);
  for (uint8_t id : ids) g_ctx.node->fire(id);
  sendOk();
}

// Puts Aputure lights to sleep (they dim to 0, then power down); a level wakes them
void handleSleep() {
  if (!authorised()) return;
  std::vector<uint8_t> ids;
  const char *err = "";
  if (!parsePathTargets(reqPath(0), ids, err)) return sendError(404, err);
  for (uint8_t id : ids) g_ctx.node->sleep(id);
  sendOk();
}

// A body that isn't JSON, or a value given that isn't a number, is refused: it used to read as
// "nothing given", so a cut-off request set the grand master to full or blacked the stage out
bool badBody(const Params &p) {
  if (p.bodyBad) sendError(400, "the body is not valid JSON");
  return p.bodyBad;
}

void handleMaster() {
  if (!authorised()) return;
  Params p;
  if (badBody(p)) return;
  double v;
  if (!p.get("value", v)) return sendError(400, "value: a number from 0 to 1");
  v = v < 0 ? 0 : v > 1 ? 1 : v;
  g_master = static_cast<float>(v);
  g_ctx.node->merger().setGrandMaster(static_cast<uint8_t>(std::lround(v * 255)));
  sendOk();
}

void handleBlackout() {
  if (!authorised()) return;
  Params p;
  if (badBody(p)) return;
  double on = 1;  // with nothing given it turns blackout on (docs/api.md)
  if (p.has("on") && !p.get("on", on)) return sendError(400, "on: true or false (or 1 or 0)");
  g_blackout = on != 0;
  g_ctx.node->merger().setBlackout(g_blackout);
  sendOk();
}

void handlePark() {
  if (!authorised()) return;
  Params p;
  std::vector<uint8_t> ids;
  const char *err = "";
  if (!parsePathTargets(reqPath(0), ids, err)) return sendError(404, err);
  for (uint8_t id : ids) {
    // Parks at what the light shows now (or a parked light's level), with any channels given replaced
    FixtureValues base;
    const int i = g_ctx.node->patch().indexOfLight(id);
    if (i >= 0 && static_cast<size_t>(i) < g_ctx.node->merger().fixtureCount()) base = g_ctx.node->merger().merged(static_cast<size_t>(i));
    g_ctx.node->park(id, valuesFrom(p, id, base));
  }
  sendOk();
}

void handleUnpark() {
  if (!authorised()) return;
  std::vector<uint8_t> ids;
  const char *err = "";
  if (!parsePathTargets(reqPath(0), ids, err)) return sendError(404, err);
  for (uint8_t id : ids) g_ctx.node->unpark(id);
  sendOk();
}

// ---- the programmer -----------------------------------------------------------------------------

// POST /api/programmer/clear?fade=1&lights=1,2,g3 (no lights = all)
void handleProgClear() {
  if (!authorised()) return;
  Params p;
  const int32_t fade = fadeArgMs(p);
  const uint32_t ms = fade < 0 ? 0 : static_cast<uint32_t>(fade);
  const std::string which = p.str("lights");
  if (which.empty() || which == "all") {
    g_ctx.playback->clearProgrammer(ms);
  } else {
    std::vector<uint8_t> ids;
    const char *err = "";
    if (!parsePathTargets(String(which.c_str()), ids, err)) return sendError(404, err);
    g_ctx.playback->clearProgrammer(ids, ms);
  }
  sendOk();
}

// POST /api/scene/{id}/edit?fade=1: the look goes into the programmer, live
void handleSceneEdit() {
  if (!authorised()) return;
  Params p;
  const int32_t fade = fadeArgMs(p);
  if (!g_ctx.playback->editScene(static_cast<uint16_t>(reqPath(0).toInt()), fade < 0 ? 0 : static_cast<uint32_t>(fade)))
    return sendError(404, "no such look");
  sendOk();
}

// POST /api/scene/{id}/update, or /api/programmer/update for the look being edited
void handleSceneUpdate(uint16_t id) {
  if (!authorised()) return;
  if (!id && !g_ctx.playback->editing()) return sendError(409, "no look is being edited");
  if (!g_ctx.playback->updateScene(id))
    return g_ctx.playback->refusal().empty() ? sendError(404, "no such look") : sendError(409, g_ctx.playback->refusal());
  showChanged();
  sendOk();
}

void handleProgCancel() {
  if (!authorised()) return;
  Params p;
  const int32_t fade = fadeArgMs(p);
  g_ctx.playback->cancelEdit(fade < 0 ? 0 : static_cast<uint32_t>(fade));
  sendOk();
}

void handleRelease() {
  if (!authorised()) return;
  g_ctx.node->effects().stopAll();
  g_ctx.playback->release();
  g_ctx.node->releaseParks();
  stopTests();
  sendOk();
}

// Sidus diagnostics: POST /api/sidus?cmd=selftest|scan runs a "sidus" command, GET returns the output
void handleSidusGet() {
  // In pieces from the log itself (O-17: two more copies of up to 6 KB were made to send it). The
  // log only grows until it is full, so the length said first is there to send.
  const size_t n = sidus_mesh::outputSize();
  g_server.setContentLength(n);
  g_server.send(200, "text/plain", "");
  char b[256];
  for (size_t at = 0; at < n;) {
    size_t got = sidus_mesh::outputPiece(at, b, std::min(sizeof b, n - at));
    if (!got) got = std::min(sizeof b, n - at), memset(b, ' ', got);  // (couldn't read it: the length still holds)
    g_server.sendContent(b, got);
    at += got;
  }
}
void handleSidusPost() {
  if (!adminOnly()) return;  // a diagnostic that takes the radio: not for the API token
  sidus_mesh::command(std::string("sidus ") + reqArg("cmd").c_str());
  sendOk();
}

void nodeJson(JsonObject o, const peers::Info &n) {
  o["id"] = n.id;
  o["name"] = n.name;
  o["ip"] = n.ip;
  o["fw"] = n.fw;
  o["board"] = n.board;
  o["mode"] = n.mode;
  o["rssi"] = n.rssi;
  o["uptimeS"] = n.uptimeS;
  o["lights"] = n.lights;
  if (n.trial) o["trial"] = true;
  if (!n.cluster.empty()) o["cluster"] = n.cluster;
  if (n.heapKB) o["heapKB"] = n.heapKB, o["heapMinKB"] = n.heapMinKB;
  if (!n.restart.empty()) o["restart"] = n.restart;
  if (n.crashes) o["crashes"] = n.crashes;
  if (n.clash) o["clash"] = true;  // two addresses are sending this ID
}

void handleNodes() {
  addCors();
  JsonDocument d;
  nodeJson(d["self"].to<JsonObject>(), g_ctx.selfInfo());
  JsonArray a = d["nodes"].to<JsonArray>();
  const uint32_t now = millis();
  for (const peers::Info &n : g_ctx.peers->nodes()) {
    JsonObject o = a.add<JsonObject>();
    nodeJson(o, n);
    o["ageS"] = (now - n.lastSeenMs) / 1000;
  }
  sendJson(200, d);
}

// ---- adopting new nodes ------------------------------------------------------------------------

std::string idHex(uint64_t id) {
  char b[13];
  snprintf(b, sizeof(b), "%012llx", static_cast<unsigned long long>(id));
  return b;
}

// GET /api/adopt: the new nodes this node hears, and how the last adoption went
void handleAdoptList() {
  JsonDocument d;
  const adopt::Scout &s = cluster_link::scout();
  d["on"] = s.on();
  JsonArray a = d["nearby"].to<JsonArray>();
  const uint32_t now = millis();
  for (const adopt::Found &f : s.nearby()) {
    JsonObject o = a.add<JsonObject>();
    o["id"] = idHex(f.id);
    o["name"] = f.name;
    o["board"] = f.board;
    o["fw"] = f.fw;
    o["code"] = f.code;
    if (f.rssi) o["rssi"] = f.rssi;
    o["ageS"] = (now - f.lastSeenMs) / 1000;
    if (f.clash(now)) o["clash"] = true;
  }
  const adopt::Scout::Job &j = s.job();
  if (j.id) {
    static const char *const kState[] = {"none", "sending", "done", "no answer"};
    JsonObject o = d["job"].to<JsonObject>();
    o["id"] = idHex(j.id);
    o["name"] = j.name;
    o["state"] = kState[static_cast<int>(j.state)];
  }
  sendJson(200, d);
}

// POST /api/adopt {"id"}: send a new node this node's Wi-Fi and cluster (sealed for it alone)
void handleAdopt() {
  if (!risky()) return;
  Params p;
  const std::string id = p.str("id");
  if (id.size() != 12) return sendError(400, "id: the node's 12-character ID");
  char *end = nullptr;
  const uint64_t v = strtoull(id.c_str(), &end, 16);
  if (!end || *end) return sendError(400, "id: the node's 12-character ID");
  std::string err;
  if (!cluster_link::adoptNode(v, err)) return sendError(409, err);
  sendOk();
}

// ---- cluster ---------------------------------------------------------------------------------

// POST /api/cluster/create {"name"}: a new cluster, with this node's settings and show as its first
void handleClusterCreate() {
  if (!risky()) return;
  Params p;
  NodeConfig &c = *g_ctx.cfg;
  if (!c.clusterName.empty()) return sendError(409, "this node is already in cluster " + c.clusterName);
  const std::string name = p.str("name");
  if (name.empty() || name.size() > 32) return sendError(400, "cluster name: 1-32 characters");
  c.clusterName = name;
  esp_fill_random(c.clusterKey, 16);
  c.clusterChannel = cluster_link::wifiChannel();
  g_ctx.configChanged();
  cluster_link::created();
  g_ctx.store->acceptLoss();
  g_ctx.store->saveNow(c);
  sendOk();
}

// GET /api/cluster/invite: what another node needs to join (the key: admin only, never cross-origin)
void handleClusterInvite() {
  if (!risky()) return;
  const NodeConfig &c = *g_ctx.cfg;
  if (c.clusterName.empty()) return sendError(409, "this node isn't in a cluster");
  char key[33];
  for (int i = 0; i < 16; i++) snprintf(key + i * 2, 3, "%02x", c.clusterKey[i]);
  JsonDocument d;
  d["name"] = c.clusterName;
  d["key"] = key;
  d["channel"] = c.clusterChannel;
  // The network every member opens when none of them has Wi-Fi
  d["apSsid"] = Net::clusterApSsid(c);
  d["apPass"] = Net::clusterApPass(c);
  sendJson(200, d);
}

// POST /api/cluster/join {"name","key","channel"}: sent by a member's page. This node's lights,
// settings and show are replaced by the cluster's at the first sync.
void handleClusterJoin() {
  addCors();
  if (!risky(true)) return;
  Params p;
  NodeConfig next = *g_ctx.cfg;
  const std::string name = p.str("name"), key = p.str("key");
  const long ch = p.num("channel", 0);
  if (name.empty() || name.size() > 32) return sendError(400, "cluster name: 1-32 characters");
  if (key.size() != 32) return sendError(400, "cluster key: 32 hex characters");
  if (ch < 1 || ch > 13) return sendError(400, "channel must be 1-13");
  for (int i = 0; i < 16; i++) {
    char b[3] = {key[i * 2], key[i * 2 + 1], 0};
    char *end;
    next.clusterKey[i] = static_cast<uint8_t>(strtoul(b, &end, 16));
    if (*end) return sendError(400, "cluster key: 32 hex characters");
  }
  // On a network the members reach each other over it whatever their channels (0.36.0: a node on
  // another access point's channel used to be refused here), so a node on Wi-Fi keeps its own
  // channel for the radio link
  const bool onWifi = g_ctx.net->mode() == Net::Mode::Wifi;
  next.clusterName = name;
  const int wc = cluster_link::wifiChannel();
  next.clusterChannel = static_cast<uint8_t>(onWifi && wc >= 1 && wc <= 13 ? wc : ch);
  std::string err;
  if (!validateConfig(next, err)) return sendError(400, err);
  const bool restart = !onWifi && g_ctx.net->apOn();  // its access point becomes the cluster's (name, channel)
  *g_ctx.cfg = next;
  g_ctx.configChanged();
  cluster_link::joined();
  g_ctx.store->acceptLoss();
  g_ctx.store->saveNow(next);
  if (restart) g_restartAt = armDeadline(millis(), 1500);
  sendOk(restart);
}

// POST /api/wifi/try {"ssid","pass"}: restart onto this network, going back to the current one by
// itself if it isn't joined in 90 s. Sent to every member when a cluster moves network.
void handleWifiTry() {
  addCors();
  if (!allow(Level::Admin, true)) return;
  Params p;
  std::string err;
  NodeConfig next = *g_ctx.cfg;
  if (!wifi_trial::start(next, p.str("ssid"), p.str("pass"), err)) return sendError(400, err);
  *g_ctx.cfg = next;
  g_ctx.store->acceptLoss();
  g_ctx.store->saveNow(next);
  if (g_ctx.showStore->dirty()) g_ctx.showStore->saveNow(*g_ctx.show);
  g_restartAt = armDeadline(millis(), 1500);
  sendOk(true);
}

// POST /api/wifi/join {"ssid","pass"}: from the node's own access point, join this network with
// the access point still up, no restart. Joined: the network is saved, the status's wifiJoin says
// the node's address, and the access point closes a few seconds later so the phone goes back to
// its own Wi-Fi, where the page opens the node. Not joined in 25 s: nothing is saved.
void handleWifiJoin() {
  if (!allow(Level::Admin)) return;
  Params p;
  NodeConfig next = *g_ctx.cfg;
  next.wifiSsid = p.str("ssid");
  next.wifiPass = p.str("pass");
  // (the password left blank for the network it already has: the one it has)
  if (next.wifiPass.empty() && next.wifiSsid == g_ctx.cfg->wifiSsid) next.wifiPass = g_ctx.cfg->wifiPass;
  std::string err;
  if (next.wifiSsid.empty()) return sendError(400, "choose a Wi-Fi network");
  if (!validateConfig(next, err)) return sendError(400, err);
  err = g_ctx.net->join(next.wifiSsid, next.wifiPass);
  if (!err.empty()) return sendError(409, err);
  JsonDocument d;
  d["ok"] = true;
  d["joining"] = true;
  sendJson(200, d);
}

// The network a join from the access point got onto: saved now (a restart then comes up on it)
void wifiJoinLoop() {
  std::string ssid, pass;
  if (!g_ctx.net->takeJoined(ssid, pass)) return;
  g_ctx.cfg->wifiSsid = ssid;
  g_ctx.cfg->wifiPass = pass;
  g_ctx.store->acceptLoss();
  g_ctx.store->saveNow(*g_ctx.cfg);
}

void handleClusterLeave() {
  if (!risky()) return;
  NodeConfig &c = *g_ctx.cfg;
  c.clusterName.clear();
  memset(c.clusterKey, 0, 16);
  g_ctx.configChanged();
  g_ctx.store->acceptLoss();
  g_ctx.store->saveNow(c);
  sendOk();
}

void handleAputurePair() {
  if (!adminOnly()) return;
  const std::string err = g_ctx.startAputurePairing();
  if (!err.empty()) return sendError(409, err);
  sendOk();
}

// Aputure lights being removed. A-137: Remove dropped the light (and its device key) at once, as
// the reset went out; a light that missed it stayed paired to this node's network, and the node had
// nothing left to reset it with. Now it stays until the light answers the reset (checkRemovals);
// one that doesn't answer is shown, and "Remove anyway" (force) drops it regardless.
// (g_removing and aputureLight are above the status)

void stopRemoving(uint8_t id) {
  for (size_t i = 0; i < g_removing.size(); i++)
    if (g_removing[i] == id) g_removing.erase(g_removing.begin() + static_cast<long>(i)), i--;
}

void dropAputure(NodeConfig &c, uint8_t id, uint16_t addr) {
  removeLight(c, id);
  stopRemoving(id);
  g_ctx.configChanged();
  sidus_mesh::forgetReset(addr);
}

// Removes an Aputure light, resetting it first so it can be paired again (here or in the Sidus app):
// 202 while the reset goes out, the light leaving the list once it answers
void handleAputureRemove() {
  if (!adminOnly()) return;
  Params p;
  const int id = static_cast<int>(p.num("id", 0));
  NodeConfig &c = *g_ctx.cfg;
  const FixtureConfig *f = aputureLight(c, id);
  if (!f) return sendError(404, "no such Aputure light");
  const uint16_t addr = f->meshAddr;
  if (p.num("force", 0)) {
    sidus_mesh::resetLight(addr, f->devKey);  // one more try as it goes (it may still be in range)
    dropAputure(c, static_cast<uint8_t>(id), addr);
    return sendOk();
  }
  if (!sidus_mesh::resetLight(addr, f->devKey))
    return sendError(409, "the node is busy with other Aputure lights: try again in a moment");
  stopRemoving(static_cast<uint8_t>(id));
  g_removing.push_back(static_cast<uint8_t>(id));
  JsonDocument d;
  d["ok"] = true;
  d["resetting"] = true;
  sendJson(202, d);
}

// The lights whose reset was answered leave the settings
void checkRemovals() {
  if (g_removing.empty()) return;
  NodeConfig &c = *g_ctx.cfg;
  for (size_t i = 0; i < g_removing.size(); i++) {
    const FixtureConfig *f = aputureLight(c, g_removing[i]);
    if (!f) {  // gone some other way (the settings replaced, the light removed)
      g_removing.erase(g_removing.begin() + static_cast<long>(i)), i--;
    } else if (sidus_mesh::resetState(f->meshAddr) == sidus_mesh::ResetState::Done) {
      dropAputure(c, g_removing[i], f->meshAddr);
      i = static_cast<size_t>(-1);  // (the list changed: from the start)
    }
  }
}

// Locate this node: its blue status LED on solid (every other pattern blinks). This node only,
// never passed to the leader; other nodes' pages call it here directly.
void handleLocate() {
  addCors();
  if (!allow(Level::Control, true)) return;
  Params p;
  if (!p.num("on", 1)) {
    g_ctx.locate(0);
    return sendOk();
  }
  double s = p.num("s", 120);  // 5 s to 10 min (default 2 min)
  s = s < 5 ? 5 : s > 600 ? 600 : s;
  g_ctx.locate(static_cast<uint32_t>(s * 1000));
  sendOk();
}

// POST /api/time {t: Unix seconds}: the page's clock, for a node whose clock isn't set (no
// internet: A-76, the schedule never ran). Once the clock is set (NTP, the cluster or this) it's
// refused, so nothing on the network can move a set clock.
void handleTime() {
  if (!authorised()) return;
  Params p;
  if (time(nullptr) >= 1700000000) return sendError(409, "the clock is already set");
  const double t = p.num("t", 0);
  if (!(t >= 1700000000 && t < 4102444800.0)) return sendError(400, "t: the time in Unix seconds");
  struct timeval tv = {static_cast<time_t>(t), 0};
  settimeofday(&tv, nullptr);
  sendOk();
}

void handleIdentify() {
  if (!authorised()) return;
  Params p;
  int id = pathLight();
  if (reqPath(0).isEmpty()) id = static_cast<int>(p.num("id", 0));
  if (p.num("stop", 0)) {
    if (id >= 1 && id <= 255) {  // that light's Flash, and any test on it (its hold is gone)
      g_ctx.node->stopIdentify(static_cast<uint8_t>(id));
      g_tests.stopOn(static_cast<uint8_t>(id));
    } else {
      stopTests();
    }
    return sendOk();
  }
  // ms: how long it flashes, 0.5-120 s (default 5 s)
  double ms = p.num("ms", 5000);
  ms = ms < 500 ? 500 : ms > 120000 ? 120000 : ms;
  if (id < 1 || id > 255 || !g_ctx.node->identify(static_cast<uint8_t>(id), static_cast<uint32_t>(ms))) return sendError(404, "no such light");
  sendOk();
}

void handleBlinkTest() {
  if (!adminOnly()) return;
  Params p;
  const int id = pathLight();
  const long hz = static_cast<long>(p.num("hz", 5));
  if (p.num("stop", 0) != 0) {
    stopTests();
    return sendOk();
  }
  if (id < 0 || hz < 1 || hz > 25 || !g_ctx.node->blinkTest(static_cast<uint8_t>(id), static_cast<uint8_t>(hz), 5000))
    return sendError(400, "light and 1-25 blinks a second needed");
  g_tests.stop(TestKind::None);  // (starting it ended every hold: the tests' too)
  sendOk();
}

void handleLedTest() {
  if (!adminOnly()) return;
  Params p;
  if (p.num("stop", 0)) {  // (A-140: it had none, and ran its 16 s whatever)
    stopTest(TestKind::Led);
    return sendOk();
  }
  const int id = pathLight();
  // Flash holds the light over every input for the whole test; the node won't send it anything
  // else meanwhile, and when Flash ends the light goes back to its look
  if (id < 0 || !g_ctx.node->identify(static_cast<uint8_t>(id), LightTests::holdMs(TestKind::Led), false))
    return sendError(404, "no such light");
  g_tests.stopOn(static_cast<uint8_t>(id), TestKind::Led);
  g_tests.startLed(static_cast<uint8_t>(id), millis());
  sendOk();
}

// Command tester: send one raw command, exactly as typed, to a light. The light is held (steady,
// over every input) for LightTests::kRawHoldMs after the last one, then goes back to its look.
// {"mode":"color"|"white","bri":1-127,"r","g","b":0-255,"warm","cold":0-255}, or {"stop":true}
LightCommand g_rawCmd;

void handleRawTest() {
  if (!adminOnly()) return;
  Params p;
  const int id = pathLight();
  if (p.num("stop", 0)) {
    stopTest(TestKind::Raw);
    return sendOk();
  }
  auto byte = [&](const char *k, int hi) { return static_cast<uint8_t>(std::max(0, std::min(hi, static_cast<int>(p.num(k, 0))))); };
  const uint8_t bri = std::max<uint8_t>(1, byte("bri", 127));
  const std::string mode = p.str("mode");
  if (mode == "white") g_rawCmd = LightCommand::white(bri, byte("warm", 255), byte("cold", 255));
  else if (mode == "color") g_rawCmd = LightCommand::color(bri, byte("r", 255), byte("g", 255), byte("b", 255), byte("warm", 255), byte("cold", 255));
  else return sendError(400, "mode must be color or white");
  if (id < 0 || !g_ctx.node->identify(static_cast<uint8_t>(id), LightTests::holdMs(TestKind::Raw), false))
    return sendError(404, "no such light");
  // A new hold first sends the hold's own white: ours goes after it (the driver's refresh resends
  // it after that)
  g_tests.stopOn(static_cast<uint8_t>(id), TestKind::Raw);
  g_tests.startRaw(static_cast<uint8_t>(id), millis());
  sendOk();
}

// White match: flips a light between its white LEDs and its RGB white every kMatchHalfMs, so the
// RGB white can be tuned until the two look the same. The tint is read from the settings at each
// flip, so changing it on the page shows at the next one.

void handleWhiteMatch() {
  if (!adminOnly()) return;
  Params p;
  const int id = pathLight();
  if (p.num("stop", 0)) {
    stopTest(TestKind::Match);
    return sendOk();
  }
  if (id < 0 || !g_ctx.node->identify(static_cast<uint8_t>(id), LightTests::holdMs(TestKind::Match), false))
    return sendError(404, "no such light");
  g_tests.stopOn(static_cast<uint8_t>(id), TestKind::Match);
  g_tests.startMatch(static_cast<uint8_t>(id), millis());  // (it starts after the hold's own white)
  sendOk();
}

// What the light tests send now: each in turn
void testsLoop() {
  for (int n = 0; n < 4; n++) {
    const LightTests::Send s = g_tests.due(millis());
    if (s.kind == TestKind::None) return;
    if (s.kind == TestKind::Led) g_ctx.drv->send(s.light, ledTestCommand(s.step), true);
    if (s.kind == TestKind::Raw) g_ctx.drv->send(s.light, g_rawCmd, true);
    if (s.kind != TestKind::Match) continue;
    const FixtureConfig *f = nullptr;
    for (const FixtureConfig &x : g_ctx.cfg->fixtures)
      if (x.lightId == s.light) f = &x;
    if (!f) continue;
    FixtureValues w;
    w.dim = 255, w.w = 255;
    g_ctx.drv->send(s.light,
                    mapBrMesh5ch(w, s.step ? WhiteSource::Rgb : WhiteSource::Auto, RgbWhite{f->rgbWhite[0], f->rgbWhite[1], f->rgbWhite[2]}),
                    true);
  }
}

// ---- group submasters and effects ----------------------------------------------------------

// /api/group/{id}/master {"value":0-1}
void handleGroupMaster() {
  if (!authorised()) return;
  Params p;
  if (badBody(p)) return;
  const long id = reqPath(0).toInt();
  double v;
  if (!p.get("value", v)) return sendError(400, "value: a number from 0 to 1");
  v = v < 0 ? 0 : v > 1 ? 1 : v;
  if (id < 1 || id > 255 || !g_ctx.node->setGroupMaster(static_cast<uint8_t>(id), static_cast<uint8_t>(std::lround(v * 255))))
    return sendError(404, "no such group");
  sendOk();
}

// /api/effect {"type":"chase","target":"g1" | "1,2" | "all","period":2,"size":1,"spread":1}
void handleEffect() {
  if (!authorised()) return;
  Params p;
  EffectSpec sp;
  if (!parseEffect(p.str("type"), sp.type)) return sendError(400, "type must be breathe, chase, rainbow, flicker or strobe");
  const char *err = "";
  std::string target = p.str("target");
  if (target.empty()) target = "all";
  if (!parsePathTargets(String(target.c_str()), sp.lights, err)) return sendError(404, err);
  if (sp.lights.empty()) return sendError(400, "no lights to run it on");
  const double period = p.num("period", 2);
  sp.periodMs = static_cast<uint32_t>(std::lround((period < 0.1 ? 0.1 : period > 60 ? 60 : period) * 1000));
  auto unit = [&](const char *k) {
    double x = p.num(k, 1);
    return static_cast<uint8_t>(std::lround((x < 0 ? 0 : x > 1 ? 1 : x) * 255));
  };
  sp.size = unit("size");
  sp.spread = unit("spread");
  const uint8_t id = g_ctx.node->startEffect(sp);
  if (!id) return sendError(409, "8 effects are running: stop one first");
  JsonDocument d;
  d["ok"] = true;
  d["id"] = id;
  sendJson(200, d);
}

void handleEffectStop() {
  if (!authorised()) return;
  const String a = reqPath(0);
  if (a == "all") {
    g_ctx.node->effects().stopAll();
    return sendOk();
  }
  const long id = a.toInt();
  if (id < 1 || id > 255 || !g_ctx.node->effects().stop(static_cast<uint8_t>(id))) return sendError(404, "no such effect");
  sendOk();
}

// ---- system: update, backup, restore, factory reset ----------------------------------------

bool g_updateAllowed = false;
bool g_updatePaused = false;  // this upload paused Bluetooth and the inputs (see WebContext::updating)
std::string g_updateError;
board_marker::Finder g_updateBoard;  // which board the file being uploaded is for (A-54)

void liveUpdating(bool on);  // the live-update server, below

// The whole upload runs inside one handleClient() call, so the loop (and the lights) wait for it.
// That's only allowed for a logged-in upload of something that can be firmware, for so long.
constexpr size_t kMaxUploadBytes = 0x1E0000;      // the app slot: nothing bigger can be firmware
constexpr uint32_t kMaxUploadMs = 4 * 60 * 1000;  // a good link takes under a minute
uint32_t g_updateStartMs = 0;
// The upload being read: its socket and when its last piece arrived. The server's form reader
// waits for the next byte with no time limit, with the main loop inside it, so an upload from a
// laptop that went to sleep or out of range held the node until its watchdog restarted it. The
// watch task (diag::everySecond) shuts such a socket, which ends the read as "interrupted".
volatile int g_uploadFd = -1;
volatile uint32_t g_uploadBeatMs = 0;
constexpr uint32_t kUploadSilentMs = 10000;
void uploadWatch() {
  const int fd = g_uploadFd;
  if (fd < 0) return;
  const uint32_t now = millis();
  if (static_cast<int32_t>(now - g_uploadBeatMs) < static_cast<int32_t>(kUploadSilentMs)) return;
  g_uploadFd = -1;
  lwip_shutdown(fd, SHUT_RDWR);
}

void handleUpdateChunk() {
  // The server also calls this for a body that isn't a form upload, and then there is no upload
  // to look at: reading it crashed the node, from one request with no login. The gate refuses
  // those now; this is in case one ever gets past it.
  if (!g_server.inUpload()) return g_server.drop();
  HTTPUpload &u = g_server.upload();
  static size_t logged = 0;
  if (u.status == UPLOAD_FILE_START) {
    g_updateError.clear();
    g_updatePaused = false;
    g_updateBoard = board_marker::Finder();
    {
      // The admin login (the API token used to do: it's for running the show, not for replacing
      // the firmware), from the node's own page or another node's, and on a node with no
      // password only over its own access point
      bool badOrigin = false;
      g_updateAllowed = verdict(Level::Risky, true, badOrigin) == access::Verdict::Allow && !badOrigin;
    }
    if (!g_updateAllowed) {
      // Not logged in: the rest isn't read. (It used to be read to the end with the watchdogs
      // fed, so anyone could hold the loop for as long as they kept sending.) The page checks
      // the login first (GET /api/auth), so nobody using it gets here.
      g_server.drop();
      return;
    }
    if (cluster_link::takingFirmware()) {
      // (Update is taken: firmware is arriving over the cluster link)
      g_updateError = "this node is taking new firmware over the cluster link right now";
      g_server.drop();
      return;
    }
    esp_task_wdt_reset(), diag::beat();
    g_updateStartMs = millis();
    g_uploadBeatMs = millis();
    g_uploadFd = g_server.client().fd();
    // (what the lights were waiting for stays queued: the advertiser is paused for the upload, and if
    // it fails they get it. Clearing it here left them on the step before, A-147)
    g_ctx.updating(true);
    liveUpdating(true);
    g_updatePaused = true;
    logged = 0;
    Serial.printf("UPDATE receiving new firmware (free memory %u KB)\n", (unsigned)(ESP.getFreeHeap() / 1024));
    if (!Update.begin(UPDATE_SIZE_UNKNOWN)) g_updateError = Update.errorString();
  } else if (u.status == UPLOAD_FILE_WRITE) {
    if (!g_updateAllowed) return;
    esp_task_wdt_reset(), diag::beat();
    g_uploadBeatMs = millis();
    const bool tooBig = u.totalSize + u.currentSize > kMaxUploadBytes;
    if (tooBig || millis() - g_updateStartMs > kMaxUploadMs) {
      if (g_updateError.empty()) g_updateError = tooBig ? "the file is too big to be firmware" : "the upload took too long";
      g_server.drop();  // the "interrupted" call that follows puts the radio and inputs back
      return;
    }
    // Built for the other board: nothing more is written, and the end refuses it
    if (g_updateError.empty()) {
      g_updateBoard.feed(u.buf, u.currentSize);
      if (g_updateBoard.otherBoard(AETHER_BOARD_NAME))
        g_updateError = "this file is for the " + g_updateBoard.board() + " board, and this node is a " AETHER_BOARD_NAME;
    }
    if (g_updateError.empty() && Update.write(u.buf, u.currentSize) != u.currentSize)
      g_updateError = Update.errorString();
    if (u.totalSize - logged >= 128 * 1024) {  // where it got to, if it ever stops
      logged = u.totalSize;
      Serial.printf("UPDATE %u KB (free memory %u KB, biggest block %u KB)\n", (unsigned)(u.totalSize / 1024),
                    (unsigned)(ESP.getFreeHeap() / 1024), (unsigned)(diag::largestBlock() / 1024));
    }
  } else if (u.status == UPLOAD_FILE_END) {
    g_uploadFd = -1;
    if (g_updateAllowed) esp_task_wdt_reset(), diag::beat();
    if (g_updateAllowed && g_updatePaused && g_updateError.empty()) {
      // The trial first: Update.end() makes the new firmware the boot image, and a power cut
      // straight after it used to start that firmware with no trial, so nothing could roll it back
      ota_guard::startTrial();
      if (!Update.end(true)) g_updateError = Update.errorString(), ota_guard::clearTrial();
    }
    if (g_updateAllowed) Serial.printf("UPDATE received %u KB%s%s\n", (unsigned)(u.totalSize / 1024), g_updateError.empty() ? "" : ": ", g_updateError.c_str());
  } else if (u.status == UPLOAD_FILE_ABORTED) {
    g_uploadFd = -1;
    // Only an upload that began writing has anything to undo. (Update belongs to a pull
    // download while one is running: aborting it from here corrupted that.)
    if (!g_updatePaused) return;
    Update.abort();
    if (g_updateError.empty()) g_updateError = "upload interrupted";
    Serial.printf("UPDATE stopped after %u KB (%s): keeping the current firmware\n", (unsigned)(u.totalSize / 1024), g_updateError.c_str());
    g_ctx.updating(false), liveUpdating(false), g_updatePaused = false;
  }
}

void handleUpdateDone() {
  g_uploadFd = -1;
  addCors();
  const bool allowed = g_updateAllowed;
  g_updateAllowed = false;  // each upload earns it again (a POST with no file used to inherit the last one's)
  if (!allowed) return risky(true) ? sendError(400, "no firmware file in the request") : void();
  if (!g_updateError.empty() || !g_updatePaused) {
    if (g_updatePaused) Update.abort(), g_ctx.updating(false), liveUpdating(false), g_updatePaused = false;
    if (g_updateError.empty()) g_updateError = "no firmware file in the request";
    return sendError(400, "update failed: " + g_updateError + " (the node keeps its current firmware)");
  }
  g_updatePaused = false;
  if (g_ctx.store->dirty()) g_ctx.store->saveNow(*g_ctx.cfg);
  if (g_ctx.showStore->dirty()) g_ctx.showStore->saveNow(*g_ctx.show);
  g_restartAt = armDeadline(millis(), 800);  // (the trial was set before the image was taken)
  sendOk(true);
}

// ---- nodes bringing each other up to date (0.32.0, aether/fw_share.h) --------------------------
// A node serves its own firmware, and a node on older firmware for the same board fetches it and
// installs it as if it had been uploaded: the same board check, trial and rollback.

fw_share::Ticket g_ticket;  // lets other nodes fetch this one's firmware (given to a logged-in page)

// GET /api/firmware/plan: the nodes to bring up to this one's version, in order, and the ones left
// as they are (and why). Read-only, like /api/nodes.
void handleFirmwarePlan() {
  addCors();
  std::string leaderName;
  if (!g_ctx.cfg->clusterName.empty()) {
    const cluster::Core &c = cluster_link::core();
    if (const cluster::Member *m = c.member(c.leader())) leaderName = m->name;
  }
  std::vector<fw_share::Node> nodes;
  for (const peers::Info &n : g_ctx.peers->nodes()) {
    fw_share::Node x;
    x.name = n.name, x.ip = n.ip, x.fw = n.fw, x.board = n.board, x.trial = n.trial, x.clash = n.clash;
    x.leader = !leaderName.empty() && n.name == leaderName && n.cluster == g_ctx.cfg->clusterName;
    nodes.push_back(x);
  }
  const fw_share::Plan p = fw_share::plan(AETHER_FW_LABEL, AETHER_BOARD_NAME, nodes);
  const peers::Info self = g_ctx.selfInfo();
  JsonDocument d;
  d["name"] = self.name;
  d["ip"] = self.ip;
  d["fw"] = AETHER_FW_LABEL;
  d["board"] = AETHER_BOARD_NAME;
  JsonArray s = d["steps"].to<JsonArray>();
  for (const fw_share::Node &n : p.steps) {
    JsonObject o = s.add<JsonObject>();
    o["name"] = n.name, o["ip"] = n.ip, o["fw"] = n.fw;
  }
  JsonArray k = d["skipped"].to<JsonArray>();
  for (const fw_share::Skip &x : p.skipped) {
    JsonObject o = k.add<JsonObject>();
    o["name"] = x.name, o["why"] = x.why;
  }
  sendJson(200, d);
}

// POST /api/firmware/ticket: for 20 minutes, other nodes may fetch this node's firmware with it
// (they have no login of their own here). Each one replaces the last.
void handleFirmwareTicket() {
  if (!risky()) return;
  uint8_t r[16];
  esp_fill_random(r, sizeof(r));
  JsonDocument d;
  d["ticket"] = g_ticket.issue(r, millis());
  d["expiresS"] = fw_share::Ticket::kTicketMs / 1000;
  d["fw"] = AETHER_FW_LABEL;
  d["board"] = AETHER_BOARD_NAME;
  sendJson(200, d);
}

// GET /api/firmware/self: this node's own firmware (the running image), for another node or a page
// to install. The admin login as for /api/update (from this node's page or another node's), or a
// ticket in X-AetherNode-Ticket. The loop waits while it's sent, as it does for an upload.
void handleFirmwareSelf() {
  addCors();
  const String t = g_server.header("X-AetherNode-Ticket");
  if (!(t.length() && g_ticket.check(t.c_str(), millis())) && !risky(true)) return;
  esp_task_wdt_reset(), diag::beat();
  const esp_partition_t *part = esp_ota_get_running_partition();
  const uint32_t size = ESP.getSketchSize();  // the image, from its header to its hash
  const String md5 = ESP.getSketchMD5();      // (worked out once, then kept)
  esp_task_wdt_reset(), diag::beat();
  if (!part || !size || size > part->size || md5.length() != 32) return sendError(500, "this node couldn't read its own firmware");
  constexpr size_t kChunk = 4096;
  std::unique_ptr<uint8_t[]> buf(new (std::nothrow) uint8_t[kChunk]);
  if (!buf) return sendError(503, "no memory free to send the firmware just now: try again in a moment");
  g_server.sendHeader("Cache-Control", "no-store");
  g_server.sendHeader("X-AetherNode-Version", AETHER_FW_LABEL);
  g_server.sendHeader("X-AetherNode-Board", AETHER_BOARD_NAME);
  g_server.sendHeader("X-AetherNode-MD5", md5);
  g_server.sendHeader("Access-Control-Expose-Headers", "X-AetherNode-Version, X-AetherNode-Board, X-AetherNode-MD5");
  g_server.sendHeader("Content-Disposition",
                      "attachment; filename=\"aethernode-" AETHER_FW_VERSION "-" AETHER_BOARD_NAME ".bin\"");
  g_server.setContentLength(size);
  g_server.send(200, "application/octet-stream", "");
  WiFiClient cl = g_server.client();
  Serial.printf("UPDATE sending this node's firmware (%u KB) to %s\n", (unsigned)(size / 1024), cl.remoteIP().toString().c_str());
  uint32_t off = 0, beat = millis();
  const uint32_t start = millis();
  while (off < size) {
    const size_t n = size - off < kChunk ? size - off : kChunk;
    if (esp_partition_read(part, off, buf.get(), n) != ESP_OK) break;
    size_t done = 0;
    while (done < n && cl.connected() && millis() - beat < kUploadSilentMs) {
      esp_task_wdt_reset(), diag::beat();
      const size_t w = cl.write(buf.get() + done, n - done);
      if (w) done += w, beat = millis();
      else delay(2);
    }
    if (done < n || millis() - start > kMaxUploadMs) break;
    off += n;
  }
  Serial.printf("UPDATE %s after %u KB of %u\n", off == size ? "sent" : "stopped sending", (unsigned)(off / 1024),
                (unsigned)(size / 1024));
}

// A fetch asked for, run from the loop once the answer has gone out
struct PullJob {
  bool due = false;
  uint32_t at = 0;
  std::string ip, ticket;
};
PullJob g_pull;

// POST /api/update/pull {"from": its address, "ticket", "fw", "board"}: fetch that node's firmware
// and install it. Called from the other node's page, so the same login as /api/update.
void handleUpdatePull() {
  addCors();
  if (!risky(true)) return;
  Params p;
  if (badBody(p)) return;
  const std::string from = p.str("from"), ticket = p.str("ticket");
  if (!fw_share::privateIpv4(from)) return sendError(400, "from: the other node's address on this network");
  if (from == g_ctx.selfInfo().ip) return sendError(400, "from: that is this node");
  if (ticket.size() != 32) return sendError(400, "ticket: the 32 characters the other node gave");
  const std::string why = fw_share::refuse(AETHER_FW_LABEL, AETHER_BOARD_NAME, p.str("fw"), p.str("board"));
  if (!why.empty()) return sendError(409, why);
  if (g_pull.due || g_updatePaused || cluster_link::takingFirmware()) return sendError(409, "an update is in progress already");
  g_pull.due = true, g_pull.at = millis(), g_pull.ip = from, g_pull.ticket = ticket;
  g_pullError.clear();
  JsonDocument d;
  d["ok"] = true;
  d["pulling"] = true;
  sendJson(200, d);
}

// Fetches and installs the firmware g_pull names: "" when it's in (the node then restarts onto it
// on trial), else what went wrong (the node keeps its firmware). The loop waits meanwhile, as for an
// upload, and Bluetooth and the inputs pause.
std::string pullFirmware() {
  IPAddress addr;
  if (!addr.fromString(g_pull.ip.c_str())) return "bad address";
  WiFiClient c;
  esp_task_wdt_reset(), diag::beat();
  if (!c.connect(addr, 80, 4000)) return "couldn't reach " + g_pull.ip;
  const std::string req = "GET /api/firmware/self HTTP/1.1\r\nHost: " + g_pull.ip +
                          "\r\nX-AetherNode: 1\r\nX-AetherNode-Ticket: " + g_pull.ticket + "\r\nConnection: close\r\n\r\n";
  c.write(reinterpret_cast<const uint8_t *>(req.data()), req.size());
  std::string head;
  uint32_t beat = millis();
  while (head.size() < 4 || head.compare(head.size() - 4, 4, "\r\n\r\n") != 0) {
    esp_task_wdt_reset(), diag::beat();
    if (head.size() > 4096) return "the other node's answer wasn't understood";
    const int ch = c.read();
    if (ch >= 0) {
      head += static_cast<char>(ch), beat = millis();
      continue;
    }
    // (the other node works out its firmware's checksum before it answers the first time: a few s)
    if (!c.connected() || millis() - beat > kUploadSilentMs) return "the other node didn't answer";
    delay(2);
  }
  fw_share::Head h;
  if (!fw_share::parseHead(head, h)) return "the other node's answer wasn't understood";
  if (h.status == 401 || h.status == 403 || h.status == 423)
    return "the other node refused (" + std::to_string(h.status) + "): its ticket has run out, start again from its page";
  if (h.status != 200) return "the other node answered " + std::to_string(h.status);
  if (const std::string why = fw_share::refuse(AETHER_FW_LABEL, AETHER_BOARD_NAME, h.fw, h.board); !why.empty()) return why;
  if (h.length <= 0 || static_cast<size_t>(h.length) > kMaxUploadBytes) return "the other node's firmware has no size, or is too big";
  constexpr size_t kChunk = 1460;
  std::unique_ptr<uint8_t[]> buf(new (std::nothrow) uint8_t[kChunk]);
  if (!buf) return "no memory free for the download";
  Serial.printf("UPDATE fetching %s from %s (%ld KB, free memory %u KB)\n", h.fw.c_str(), g_pull.ip.c_str(), h.length / 1024,
                (unsigned)(ESP.getFreeHeap() / 1024));
  g_ctx.updating(true), liveUpdating(true), g_updatePaused = true;
  std::string err;
  if (!Update.begin(static_cast<size_t>(h.length))) err = Update.errorString();
  if (err.empty() && !h.md5.empty()) Update.setMD5(h.md5.c_str());
  board_marker::Finder board;
  size_t got = 0, logged = 0;
  const size_t total = static_cast<size_t>(h.length);
  const uint32_t start = millis();
  beat = millis();
  while (err.empty() && got < total) {
    esp_task_wdt_reset(), diag::beat();
    const int avail = c.available();
    if (avail <= 0) {
      if (!c.connected()) err = "the other node stopped sending";
      else if (millis() - beat > kUploadSilentMs) err = "the download stalled";
      else delay(1);
      continue;
    }
    size_t want = static_cast<size_t>(avail) < kChunk ? static_cast<size_t>(avail) : kChunk;
    if (want > total - got) want = total - got;
    const int n = c.read(buf.get(), want);
    if (n <= 0) continue;
    beat = millis();
    board.feed(buf.get(), static_cast<size_t>(n));
    if (board.otherBoard(AETHER_BOARD_NAME)) err = "that firmware is for the " + board.board() + " board, and this node is a " AETHER_BOARD_NAME;
    else if (Update.write(buf.get(), static_cast<size_t>(n)) != static_cast<size_t>(n)) err = Update.errorString();
    got += static_cast<size_t>(n);
    if (millis() - start > kMaxUploadMs) err = "the download took too long";
    if (got - logged >= 256 * 1024) logged = got, Serial.printf("UPDATE %u KB\n", (unsigned)(got / 1024));
  }
  c.stop();
  if (err.empty()) {
    // The trial first, as for an upload: Update.end() makes it the boot image
    ota_guard::startTrial();
    if (!Update.end()) err = Update.errorString(), ota_guard::clearTrial();
  } else {
    Update.abort();
  }
  if (!err.empty()) g_ctx.updating(false), liveUpdating(false);
  g_updatePaused = false;
  return err;
}

void pullLoop() {
  if (!g_pull.due || millis() - g_pull.at < 500) return;  // the answer to the request goes out first
  g_pull.due = false;
  // (firmware began arriving over the cluster link in the moment since it was asked for)
  const std::string err = cluster_link::takingFirmware() ? "this node is taking new firmware over the cluster link" : pullFirmware();
  g_pull.ticket.clear();
  if (!err.empty()) {
    g_pullError = err;
    Serial.printf("UPDATE from %s failed: %s (keeping the current firmware)\n", g_pull.ip.c_str(), err.c_str());
    return;
  }
  Serial.println("UPDATE fetched and installed: restarting onto it");
  if (g_ctx.store->dirty()) g_ctx.store->saveNow(*g_ctx.cfg);
  if (g_ctx.showStore->dirty()) g_ctx.showStore->saveNow(*g_ctx.show);
  g_restartAt = armDeadline(millis(), 800);
}

// POST /api/cluster/firmware {"node": <member ID>}: send this node's running firmware to that
// member over the cluster link (0.39.0, aether/fw_link.h). It takes it if it's for the same board
// and newer, installs it and restarts; how it goes shows in the status (cluster.fwSend).
// {"cancel": true} stops it (the member keeps its firmware).
void handleClusterFirmware() {
  if (!risky()) return;
  Params p;
  if (p.num("cancel", 0)) {
    cluster_link::cancelFirmware();
    return sendOk();
  }
  const std::string node = p.str("node");
  char *end = nullptr;
  const uint64_t v = strtoull(node.c_str(), &end, 16);
  if (node.size() != 12 || !end || *end) return sendError(400, "node: the member's 12-character ID");
  if (g_pull.due || g_updatePaused) return sendError(409, "this node is installing an update");
  esp_task_wdt_reset(), diag::beat();
  std::string err;
  if (!cluster_link::sendFirmware(v, err)) return sendError(409, err);
  esp_task_wdt_reset(), diag::beat();
  sendOk();
}

void handleBackup() {
  if (!risky()) return;
  Params p;
  const std::string pw = p.str("password");
  if (pw.size() < 6) return sendError(400, "backup password: at least 6 characters");
  esp_task_wdt_reset(), diag::beat();
  const std::string b = makeBackup(*g_ctx.cfg, *g_ctx.show, pw);
  if (b.empty()) return sendError(500, "couldn't encrypt the backup");
  g_server.sendHeader("Cache-Control", "no-store");
  g_server.send(200, "application/json", b.c_str());
}

void handleRestore() {
  if (!risky()) return;
  JsonDocument d;
  if (deserializeJson(d, reqArg("plain")) != DeserializationError::Ok) return sendError(400, "not valid JSON");
  std::string backupJson;
  serializeJson(d["backup"], backupJson);
  const std::string pw = d["password"] | "";
  NodeConfig cfg;
  Show show;
  std::string err;
  esp_task_wdt_reset(), diag::beat();
  if (!readBackup(backupJson, pw, cfg, show, err)) return sendError(400, err);
  keepSidusUsed(*g_ctx.cfg, cfg);  // the backup's list of used Aputure sender addresses is older than ours
  *g_ctx.cfg = cfg;
  *g_ctx.show = show;
  kept_show::forget();  // the backup's show starts afresh after the restart
  g_ctx.store->acceptLoss();
  g_ctx.showStore->acceptLoss();
  const bool savedCfg = g_ctx.store->saveNow(cfg), savedShow = g_ctx.showStore->saveNow(show);
  if (!savedCfg || !savedShow)
    return sendError(507, std::string("restored, but the ") + (savedCfg ? "show" : "settings") +
                              " couldn't be saved to the node's storage: it would be gone after a restart. Try again.");
  g_restartAt = armDeadline(millis(), 1000);
  sendOk(true);
}

void handleFactoryReset() {
  if (!risky()) return;
  Params p;
  if (p.str("confirm") != "RESET") return sendError(400, "send confirm=RESET");
  g_ctx.store->erase();
  g_ctx.showStore->erase();
  g_ctx.store->markClean();
  kept_show::forget();  // (not the old show back after the restart)
  wifi_trial::forget();  // (a trial's networks: A-133)
  g_restartAt = armDeadline(millis(), 800);
  sendOk(true);
}

// ---- show editing ----------------------------------------------------------------------------

void handleGetShow() {
  const std::string json = showToJson(*g_ctx.show);
  if (json.empty()) return sendError(503, "not enough free memory just now: try again");
  g_server.sendHeader("Cache-Control", "no-store");
  g_server.sendHeader("X-Show-Version", String(*g_ctx.showVersion));  // to send back as ?base= with a save
  g_server.send(200, "application/json", json.c_str());
}

// POST /api/show?base=<revision>: the whole show, on top of the revision the page loaded (the
// X-Show-Version of its GET, or the status's showVersion). 409 if the show has changed since: a
// page open since morning used to undo everything recorded and re-timed from other pages. With no
// base (Companion, a script, a page from before 0.19.19) it's taken as it is.
void handlePostShow() {
  if (!adminOnly()) return;
  const bool hasBase = g_server.hasArg("base");
  // A browser page that names no revision is a page loaded under firmware from before 0.19.19,
  // still open: its copy of the show is as old as it is. (Scripts and Companion send no Origin.)
  if (!hasBase && g_server.header("Origin").length())
    return sendError(409, "this page was loaded before the node was updated: reload it");
  if (hasBase && showAtLeader())
    return sendError(409, "the cluster's leader is still making the last change to the show: try again in a moment");
  // A member holds a newer version of the show than this node: what this page loaded is not the
  // newest, whatever revision it names. Saved here, it would go out over the other change or be
  // thrown away when that one arrives.
  if (hasBase && !g_ctx.cfg->clusterName.empty() && cluster_link::core().behind())
    return sendError(409, "this node hasn't got the cluster's newest show yet: try again in a moment");
  const String &body = reqArg("plain");
  std::string err;
  uint32_t rev = *g_ctx.showVersion;
  const ShowEdit r = applyShowEdit(body.c_str(), body.length(), hasBase, strtoul(g_server.arg("base").c_str(), nullptr, 10), rev,
                                   *g_ctx.show, err, g_ctx.playback->mayGrow);
  if (r == ShowEdit::Stale || r == ShowEdit::TooBig) return sendError(409, err);
  if (r == ShowEdit::Bad) return sendError(400, err);
  showChanged();
  JsonDocument d;
  d["ok"] = true;
  d["showVersion"] = *g_ctx.showVersion;
  sendJson(200, d);
}

void handleRecord() {
  if (!authorised()) return;
  Params p;
  const int32_t fade = fadeArgMs(p);
  const double want = p.num("id", 0);
  if (!(want >= 0 && want <= 999)) return sendError(400, "look id must be 1-999");
  // new: the id is for a new look (a page on a member picks it, as the leader can't send one
  // back). If a look has it by now, nothing is recorded: it used to be replaced.
  const bool isNew = p.num("new", 0) != 0;
  if (isNew && want > 0 && findScene(*g_ctx.show, static_cast<uint16_t>(want)))
    return sendError(409, "look " + std::to_string(static_cast<int>(want)) + " already exists");
  const uint16_t id = g_ctx.playback->record(p.str("name"), fade < 0 ? 2000 : static_cast<uint32_t>(fade),
                                             static_cast<uint16_t>(want), isNew);
  if (!id) return sendError(409, g_ctx.playback->refusal().empty() ? "the show is full" : g_ctx.playback->refusal());
  showChanged();
  JsonDocument d;
  d["ok"] = true;
  d["id"] = id;
  sendJson(200, d);
}

void handleSceneDelete() {
  if (!authorised()) return;
  if (!g_ctx.playback->deleteScene(static_cast<uint16_t>(reqPath(0).toInt()))) return sendError(404, "no such scene");
  showChanged();
  sendOk();
}

// POST /api/scene/{id}/set {name, fade, number}: a scene's name, stored fade or number (1-999;
// its cues, schedule events and the power-up scene follow), and nothing else
void handleSceneSet() {
  if (!authorised()) return;
  Params p;
  if (badBody(p)) return;
  uint16_t id = static_cast<uint16_t>(reqPath(0).toInt());
  if (p.has("number")) {
    double n;
    if (!p.get("number", n) || n != std::floor(n) || n < 1 || n > 999) return sendError(400, "number must be 1-999");
    switch (g_ctx.playback->renumberScene(id, static_cast<uint16_t>(n))) {
      case Playback::Renumber::Done: break;
      case Playback::Renumber::NoScene: return sendError(404, "no such scene");
      case Playback::Renumber::Taken: return sendError(409, "another scene has that number");
      case Playback::Renumber::Bad: return sendError(400, "number must be 1-999");
    }
    id = static_cast<uint16_t>(n);
    if (!p.has("fade") && p.str("name").empty()) {
      showChanged();
      return sendOk();
    }
  }
  int32_t fadeMs = -1;
  if (p.has("fade")) {
    double s;
    if (!p.get("fade", s) || !(s >= 0 && s <= 600)) return sendError(400, "fade must be 0-600 s");
    fadeMs = static_cast<int32_t>(std::lround(s * 1000));
  }
  const std::string name = p.str("name");
  if (fadeMs < 0 && name.empty()) return sendError(400, "give a name, a fade or a number");
  if (!g_ctx.playback->setScene(id, name, fadeMs))
    return g_ctx.playback->refusal().empty() ? sendError(404, "no such scene") : sendError(409, g_ctx.playback->refusal());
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

namespace {
// Control: what a cluster member passes on to the leader. Each is a POST.
struct ControlRoute {
  const char *pattern;  // {} = a part the handler reads with reqPath
  void (*handler)();
};
const ControlRoute kControlRoutes[] = {
    {"/api/scene/{}/go", handleSceneGo},
    {"/api/scene/{}/release", handleSceneRelease},
    {"/api/look/{}/release", handleSceneRelease},
    {"/api/cue/release", handleCueRelease},
    {"/api/list/{}/release", handleListRelease},
    {"/api/scene/{}/delete", handleSceneDelete},
    {"/api/scene/{}/edit", handleSceneEdit},
    {"/api/scene/{}/update", [] { handleSceneUpdate(static_cast<uint16_t>(reqPath(0).toInt())); }},
    {"/api/scene/{}/set", handleSceneSet},
    {"/api/programmer/clear", handleProgClear},
    {"/api/programmer/update", [] { handleSceneUpdate(0); }},
    {"/api/programmer/cancel", handleProgCancel},
    {"/api/scene/record", handleRecord},
    {"/api/look/{}/go", handleSceneGo},
    {"/api/look/record", handleRecord},
    {"/api/cue/go", handleCueGo},
    {"/api/cue/back", handleCueBack},
    {"/api/cue/{}/go", handleCueGoTo},
    {"/api/list/{}/go", handleListGo},
    {"/api/list/{}/back", handleListBack},
    {"/api/list/{}/cue/{}/go", handleListGoTo},
    {"/api/fixture/{}", handleFixture},
    {"/api/fire/{}", handleFire},
    {"/api/sleep/{}", handleSleep},
    {"/api/master", handleMaster},
    {"/api/blackout", handleBlackout},
    {"/api/park/{}", handlePark},
    {"/api/unpark/{}", handleUnpark},
    {"/api/release", handleRelease},
    {"/api/identify", handleIdentify},
    {"/api/identify/{}", handleIdentify},
    {"/api/group/{}/master", handleGroupMaster},
    {"/api/effect", handleEffect},
    {"/api/effect/{}/stop", handleEffectStop},
    {"/api/powerup", handlePowerUp},
};

bool matchRoute(const char *pattern, const String &uri, std::vector<String> &parts) {
  parts.clear();
  const char *p = pattern;
  int i = 0;
  const int n = uri.length();
  while (*p) {
    if (p[0] == '{' && p[1] == '}') {
      const int start = i;
      while (i < n && uri[i] != '/') i++;
      if (i == start) return false;
      parts.push_back(uri.substring(start, i));
      p += 2;
      continue;
    }
    if (i >= n || uri[i] != *p) return false;
    i++, p++;
  }
  return i == n;
}

String urlDecode(const String &s) {
  String o;
  o.reserve(s.length());
  for (unsigned i = 0; i < s.length(); i++) {
    const char c = s[i];
    if (c == '+') {
      o += ' ';
    } else if (c == '%' && i + 2 < s.length() + 0 && isxdigit(static_cast<unsigned char>(s[i + 1])) &&
               isxdigit(static_cast<unsigned char>(s[i + 2]))) {
      o += static_cast<char>(strtol(s.substring(i + 1, i + 3).c_str(), nullptr, 16));
      i += 2;
    } else {
      o += c;
    }
  }
  return o;
}

String urlEncode(const String &s) {
  static const char *hex = "0123456789ABCDEF";
  String o;
  for (unsigned i = 0; i < s.length(); i++) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~' || c == ',') {
      o += static_cast<char>(c);
    } else {
      o += '%';
      o += hex[c >> 4];
      o += hex[c & 15];
    }
  }
  return o;
}

// A member: send this request to the leader instead of running it (true = answered)
bool passToLeader() {
  if (strcmp(cluster_link::role(), "starting") == 0) {
    if (authorised()) sendError(503, "joining the cluster: try again in a moment");
    return true;
  }
  if (!cluster_link::forwardControl()) return false;
  if (!authorised()) return true;  // this node's own password first
  String cmd = g_server.uri();
  char sep = '?';
  for (int i = 0; i < g_server.args(); i++) {
    if (g_server.argName(i) == "plain") continue;
    cmd += sep;
    sep = '&';
    cmd += urlEncode(g_server.argName(i)) + "=" + urlEncode(g_server.arg(i));
  }
  cmd += '\n';
  if (g_server.hasArg("plain")) cmd += g_server.arg("plain");
  const uint16_t seq = cluster_link::sendControl(std::string(cmd.c_str(), cmd.length()));
  if (!seq) {
    sendError(cmd.length() > cluster::kMaxControl ? 413 : 503,
              cmd.length() > cluster::kMaxControl ? "too long to pass on to the cluster's leader"
                                                  : "the cluster has no leader to pass this to");
    return true;
  }
  {
    // the show changes there, and comes back as a new version of the cluster's show
    const String u = g_server.uri();
    if (u.endsWith("/record") || u.endsWith("/update") || u.endsWith("/delete") || u == "/api/powerup" ||
        (u.startsWith("/api/scene/") && u.endsWith("/set"))) {
      g_showAtLeaderMs = millis() | 1;
      g_showAtLeaderRev = *g_ctx.showVersion;
    }
  }
  // Accepted, not done (A-62: it answered 200 before the leader had run it, so a refused Record
  // or a lost GO looked done). It runs on the leader: its result shows in the status under
  // cluster.results with this sequence number, a moment later.
  JsonDocument d;
  d["ok"] = true;
  d["via"] = "leader";
  d["seq"] = seq;
  sendJson(202, d);
  return true;
}

void liveBegin();  // the live-update server, below
void liveLoop();

// The page's validator: a hash of the page as built, so a firmware with a changed page is never
// served from a stale copy. A reload of an unchanged page is answered 304, one small packet,
// where the whole 44 KB used to go each time, on the loop, the lights waiting (O-07)
const char *pageTag() {
  static char tag[12] = "";
  if (!tag[0]) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < kPageGzLen; i++) h = (h ^ kPageGz[i]) * 16777619u;
    snprintf(tag, sizeof tag, "\"%08lx\"", static_cast<unsigned long>(h));
  }
  return tag;
}
}  // namespace

void Web::begin(const WebContext &ctx) {
  g_ctx = ctx;
  static const char *headers[] = {"Authorization", "Origin", "Content-Type", "X-AetherNode", "If-None-Match", "X-AetherNode-Ticket"};
  g_server.collectHeaders(headers, 6);
  diag::everySecond(uploadWatch);

  g_server.on("/", HTTP_GET, [] {
    // No other site may show the page in a frame (one could lay a lure over Blackout, A-50)
    g_server.sendHeader("X-Frame-Options", "DENY");
    g_server.sendHeader("Content-Security-Policy", "frame-ancestors 'none'");
    g_server.sendHeader("X-Content-Type-Options", "nosniff");
    // The browser may keep it, asking each time whether it changed (O-07)
    g_server.sendHeader("Cache-Control", "no-cache");
    g_server.sendHeader("ETag", pageTag());
    if (g_server.header("If-None-Match").indexOf(pageTag()) >= 0) return g_server.send(304);
    g_server.sendHeader("Content-Encoding", "gzip");
    g_server.send_P(200, "text/html", reinterpret_cast<const char *>(kPageGz), kPageGzLen);
  });
  g_server.on("/api/changelog", HTTP_GET, [] {
    g_server.sendHeader("Content-Encoding", "gzip");
    g_server.sendHeader("Cache-Control", "no-cache");  // a new firmware brings a new changelog
    g_server.send_P(200, "application/json", reinterpret_cast<const char *>(kChangelogGz), kChangelogGzLen);
  });
  g_server.on("/api/status", HTTP_GET, handleStatus);
  g_server.on("/api/events", HTTP_GET, handleEvents);
  g_server.on("/api/config", HTTP_GET, handleGetConfig);
  g_server.on("/api/config", HTTP_POST, handlePostConfig);
  g_server.on("/api/pairing", HTTP_POST, handlePairing);
  g_server.on("/api/reboot", HTTP_POST, handleReboot);
  g_server.on("/api/wifi/scan", HTTP_GET, handleScan);
  g_server.on("/api/wifi/scan", HTTP_POST, handleScanStart);
  g_server.on("/api/auth", HTTP_GET, handleAuth);
  g_server.on("/api/login", HTTP_POST, handleLogin);
  g_server.on("/api/auth", HTTP_OPTIONS, handleOptions);
  g_server.on("/api/token", HTTP_GET, handleGetToken);
  g_server.on("/api/token/new", HTTP_POST, handleNewToken);

  // "Looks" on the page; the scene paths stay so existing Companion buttons keep working
  for (const ControlRoute &r : kControlRoutes) {
    auto run = [h = r.handler] {
      if (!passToLeader()) h();
    };
    if (strstr(r.pattern, "{}")) g_server.on(UriBraces(r.pattern), HTTP_POST, run);
    else g_server.on(r.pattern, HTTP_POST, run);
  }
  g_server.on("/api/sidus", HTTP_GET, handleSidusGet);
  g_server.on("/api/sidus", HTTP_POST, handleSidusPost);
  g_server.on("/api/aputure/pair", HTTP_POST, handleAputurePair);
  g_server.on("/api/nodes", HTTP_GET, handleNodes);
  g_server.on("/api/status", HTTP_OPTIONS, handleOptions);
  g_server.on("/api/update", HTTP_OPTIONS, handleOptions);
  g_server.on("/api/cluster/create", HTTP_POST, handleClusterCreate);
  g_server.on("/api/cluster/invite", HTTP_GET, handleClusterInvite);
  g_server.on("/api/locate", HTTP_POST, handleLocate);
  g_server.on("/api/time", HTTP_POST, handleTime);
  g_server.on("/api/locate", HTTP_OPTIONS, handleOptions);
  g_server.on("/api/adopt", HTTP_GET, handleAdoptList);
  g_server.on("/api/adopt", HTTP_POST, handleAdopt);
  g_server.on("/api/cluster/join", HTTP_POST, handleClusterJoin);
  g_server.on("/api/cluster/join", HTTP_OPTIONS, handleOptions);
  g_server.on("/api/cluster/leave", HTTP_POST, handleClusterLeave);
  g_server.on("/api/cluster/firmware", HTTP_POST, handleClusterFirmware);
  g_server.on("/api/wifi/try", HTTP_POST, handleWifiTry);
  g_server.on("/api/wifi/join", HTTP_POST, handleWifiJoin);
  g_server.on("/api/wifi/try", HTTP_OPTIONS, handleOptions);
  g_server.on("/api/aputure/remove", HTTP_POST, handleAputureRemove);
  g_server.on(UriBraces("/api/blinktest/{}"), HTTP_POST, handleBlinkTest);
  g_server.on(UriBraces("/api/ledtest/{}"), HTTP_POST, handleLedTest);
  g_server.on(UriBraces("/api/rawtest/{}"), HTTP_POST, handleRawTest);
  g_server.on(UriBraces("/api/whitematch/{}"), HTTP_POST, handleWhiteMatch);
  g_server.on("/api/show", HTTP_GET, handleGetShow);
  g_server.on("/api/show", HTTP_POST, handlePostShow);
  g_server.on("/api/update", HTTP_POST, handleUpdateDone, handleUpdateChunk);
  g_server.on("/api/firmware/plan", HTTP_GET, handleFirmwarePlan);
  g_server.on("/api/firmware/ticket", HTTP_POST, handleFirmwareTicket);
  g_server.on("/api/firmware/self", HTTP_GET, handleFirmwareSelf);
  g_server.on("/api/firmware/self", HTTP_OPTIONS, handleOptions);
  g_server.on("/api/update/pull", HTTP_POST, handleUpdatePull);
  g_server.on("/api/update/pull", HTTP_OPTIONS, handleOptions);
  g_server.on("/api/backup", HTTP_POST, handleBackup);
  g_server.on("/api/restore", HTTP_POST, handleRestore);
  g_server.on("/api/factory-reset", HTTP_POST, handleFactoryReset);
  g_server.onNotFound(handleNotFound);
  g_server.begin();
  liveBegin();
}

void Web::loop() {
  g_server.handleClient();
  liveLoop();
  checkRemovals();
  testsLoop();
  wifiJoinLoop();
  pullLoop();
  if (deadlinePassed(g_restartAt, millis())) ESP.restart();
}

// ---- live updates: a minimal WebSocket server on port 81 ---------------------------------------
// Open pages connect to ws://<node>:81/ and get the status JSON (as GET /api/status) whenever it
// changes, up to 4 times a second, and at least every 2 s. Server to page only: anything a page
// sends is ignored, except a close. Pages fall back to polling if it can't connect.
// Nothing here waits on a page: a page that stops reading (a phone asleep, a weak link) is
// dropped as soon as its update doesn't fit, and it reconnects when it wakes. (0.16.0 and before
// waited up to 10 s per write, which stalled the whole node and used up its memory.)
namespace {

constexpr uint16_t kLivePort = 81;
constexpr int kLiveClients = 3;
WiFiServer g_live(kLivePort);
WiFiClient g_liveC[kLiveClients];
uint32_t g_liveKey = 0;  // what was sent last, without its counters (aether/live_key.h, O-08)
uint32_t g_liveAt = 0, g_liveFullAt = 0;

// A page that has connected and is still sending its request. The request is collected as it
// arrives, a loop pass at a time: nothing here waits. (It used to be read with a timeout meant as
// 400 ms that WiFiClient takes in seconds, so one connection that sent nothing held the loop
// until the watchdog restarted the node.)
struct LivePending {
  bool on = false;
  WiFiClient c;
  uint32_t at = 0;
  std::string head;
};
constexpr int kLivePending = 2;
LivePending g_livePend[kLivePending];

// The reply that makes it a WebSocket; false if it couldn't be made or sent
bool wsAccept(WiFiClient &c, const std::string &key) {
  const std::string in = key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
  uint8_t sha[20];
  if (mbedtls_md(mbedtls_md_info_from_type(MBEDTLS_MD_SHA1), reinterpret_cast<const unsigned char *>(in.c_str()), in.size(), sha) != 0) return false;
  unsigned char acc[32];
  size_t n = 0;
  if (mbedtls_base64_encode(acc, sizeof(acc) - 1, &n, sha, sizeof(sha)) != 0) return false;
  acc[n] = 0;
  char reply[160];
  const int len = snprintf(reply, sizeof(reply),
                           "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: %s\r\n\r\n",
                           reinterpret_cast<const char *>(acc));
  return lwip_send(c.fd(), reply, static_cast<size_t>(len), MSG_DONTWAIT) == len;
}

// One frame in one go, without waiting. False if it didn't all go: the page isn't keeping up
// (half a frame would garble the rest anyway), so the caller drops it.
bool wsSend(WiFiClient &c, const String &msg) {
  const size_t n = msg.length();
  if (n > 0xFFFF) return false;
  // The frame header and the message go out in one call, straight from the message: no copy
  // (a 3 KB copy per page is what ran out of memory on a busy leader)
  uint8_t h[4] = {0x81, 0, 0, 0};  // FIN + text
  size_t hl = 2;
  if (n < 126) {
    h[1] = static_cast<uint8_t>(n);
  } else {
    h[1] = 126, h[2] = static_cast<uint8_t>(n >> 8), h[3] = static_cast<uint8_t>(n & 0xFF), hl = 4;
  }
  const int fd = c.fd();
  if (fd < 0) return false;
  struct iovec iov[2];
  iov[0].iov_base = h, iov[0].iov_len = hl;
  iov[1].iov_base = const_cast<char *>(msg.c_str()), iov[1].iov_len = n;
  struct msghdr m = {};
  m.msg_iov = iov, m.msg_iovlen = 2;
  const int sent = lwip_sendmsg(fd, &m, MSG_DONTWAIT);
  return sent == static_cast<int>(hl + n);
}

void liveBegin() { g_live.begin(); }

// An update is coming in: the open pages are dropped and the live server closed, so nothing
// piles up in memory while the loop is busy writing flash (the pages reconnect afterwards)
void liveUpdating(bool on) {
  if (on) {
    for (WiFiClient &c : g_liveC) c.stop();
    for (LivePending &p : g_livePend) p.c.stop(), p.head = std::string(), p.on = false;
    g_live.end();
  } else {
    g_live.begin();
  }
}

void liveLoop() {
  // New connections wait in a pending slot until their request has arrived
  WiFiClient nc = g_live.available();
  if (nc) {
    LivePending *free = nullptr;
    for (LivePending &p : g_livePend)
      if (!p.on) free = &p;
    if (free) {
      free->on = true;
      free->c = nc;
      free->at = millis();
      free->head.clear();
    } else {
      nc.stop();  // two are already mid-request: this one tries again in 3 s
    }
  }
  for (LivePending &p : g_livePend) {
    if (!p.on) continue;
    web_guard::Ws r = web_guard::Ws::More;
    std::string key, origin, host;
    char buf[256];
    while (r == web_guard::Ws::More && p.c.available() > 0) {
      const int n = p.c.read(reinterpret_cast<uint8_t *>(buf), sizeof(buf));
      if (n <= 0) break;
      r = web_guard::wsFeed(p.head, buf, static_cast<size_t>(n), key, &origin, &host);
    }
    if (r == web_guard::Ws::Ready && !web_guard::wsOriginAllowed(origin, host)) {
      static const char no[] = "HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\n\r\n";
      lwip_send(p.c.fd(), no, sizeof(no) - 1, MSG_DONTWAIT);
      r = web_guard::Ws::Bad;
    }
    if (r == web_guard::Ws::More && p.c.connected() && millis() - p.at < web_guard::kWsHandshakeMs) continue;
    int slot = -1;
    for (int i = 0; i < kLiveClients; i++)
      if (!g_liveC[i] || !g_liveC[i].connected()) slot = i;
    if (r == web_guard::Ws::Ready && slot >= 0 && wsAccept(p.c, key)) {
      g_liveC[slot] = p.c;
      g_liveC[slot].setNoDelay(true);
      g_liveFullAt = 0;  // send the new page everything at once
    } else if (r == web_guard::Ws::Ready) {
      static const char busy[] = "HTTP/1.1 503 Busy\r\nContent-Length: 0\r\n\r\n";
      lwip_send(p.c.fd(), busy, sizeof(busy) - 1, MSG_DONTWAIT);
    }
    p.c.stop();  // (a page that got a slot keeps its connection: g_liveC holds it too)
    p.head = std::string();
    p.on = false;
  }
  // Drop closed ones; a close frame (opcode 8) from a page closes it
  bool any = false;
  for (WiFiClient &c : g_liveC) {
    if (!c) continue;
    if (!c.connected()) {
      c.stop();
      continue;
    }
    if (c.available()) {
      uint8_t b[64];
      const int r = c.read(b, sizeof(b));
      if (r > 0 && (b[0] & 0x0F) == 0x8) {
        c.stop();
        continue;
      }
    }
    any = true;
  }
  const uint32_t now = millis();
  if (!any || now - g_liveAt < 250) return;
  g_liveAt = now;
  JsonDocument d;
  buildStatus(d);
  // A change on stage goes at once; counters and memory alone once a second (O-08: the whole
  // status went four times a second, as its counters never matched the copy kept to compare)
  const uint32_t key = live_key::of(d.as<JsonVariantConst>());
  if (key == g_liveKey && now - g_liveFullAt < 1000) return;
  g_liveKey = key;
  g_liveFullAt = now;
  String out;
  out.reserve(static_cast<unsigned>(measureJson(d)) + 1);
  serializeJson(d, out);
  for (WiFiClient &c : g_liveC)
    if (c && c.connected() && !wsSend(c, out)) c.stop();
}

}  // namespace

int Web::runControl(const std::string &cmd) {
  if (!cmd.empty() && cmd[0] == '\x01') {  // an OSC packet
    onOsc(reinterpret_cast<const uint8_t *>(cmd.data() + 1), cmd.size() - 1, true);
    return 200;
  }
  const size_t nl = cmd.find('\n');
  const std::string line = cmd.substr(0, nl);
  const size_t q = line.find('?');
  const String uri(line.substr(0, q).c_str());
  ControlRequest req;
  if (q != std::string::npos) {
    String qs(line.substr(q + 1).c_str());
    int from = 0;
    while (from < static_cast<int>(qs.length())) {
      int amp = qs.indexOf('&', from);
      if (amp < 0) amp = qs.length();
      const String kv = qs.substring(from, amp);
      const int eq = kv.indexOf('=');
      if (kv.length()) req.args.emplace_back(urlDecode(eq < 0 ? kv : kv.substring(0, eq)), eq < 0 ? String() : urlDecode(kv.substring(eq + 1)));
      from = amp + 1;
    }
  }
  if (nl != std::string::npos && nl + 1 < cmd.size()) req.args.emplace_back("plain", String(cmd.substr(nl + 1).c_str()));
  for (const ControlRoute &r : kControlRoutes) {
    if (!matchRoute(r.pattern, uri, req.path)) continue;
    g_control = &req;
    r.handler();
    g_control = nullptr;
    return req.code ? req.code : 200;
  }
  return 404;
}

void Web::setMaster(uint8_t level, bool blackout) {
  g_master = level / 255.f;
  g_ctx.node->merger().setGrandMaster(level);
  g_blackout = blackout;
  g_ctx.node->merger().setBlackout(blackout);
}

void Web::onOsc(const uint8_t *buf, size_t len, bool fromMember) {
  using K = OscAction::Kind;
  // A member: the show runs on the leader
  if (!fromMember && strcmp(cluster_link::role(), "starting") == 0) return;  // joining: nothing runs here yet
  if (!fromMember && cluster_link::forwardControl()) {
    std::string cmd(1, '\x01');
    cmd.append(reinterpret_cast<const char *>(buf), len);
    cluster_link::sendControl(cmd);  // too long for one frame: dropped, as a lost UDP packet would be
    return;
  }
  std::vector<OscMsg> msgs;
  if (!parseOscPacket(buf, len, msgs)) return;
  for (const OscMsg &m : msgs) {
    OscAction a;
    std::string err;
    if (!oscToAction(m, a, err)) continue;
    switch (a.kind) {
      case K::CueGo: g_ctx.playback->cueGo(a.list); break;
      case K::CueBack: g_ctx.playback->cueBack(a.list); break;
      case K::CueGoTo:
        if (a.n >= 1) g_ctx.playback->cueGoTo(static_cast<size_t>(a.n - 1), a.list);
        break;
      case K::LookGo: g_ctx.playback->goScene(static_cast<uint16_t>(a.n), a.fadeMs); break;
      case K::LookRelease: g_ctx.playback->releaseScene(static_cast<uint16_t>(a.n), a.fadeMs); break;
      case K::ListRelease: g_ctx.playback->releaseList(a.list, a.fadeMs); break;
      case K::Master:
        g_master = a.level / 255.f;
        g_ctx.node->merger().setGrandMaster(a.level);
        break;
      case K::GroupMaster: g_ctx.node->setGroupMaster(static_cast<uint8_t>(a.n), a.level); break;
      case K::Blackout:
        g_blackout = a.level != 0;
        g_ctx.node->merger().setBlackout(g_blackout);
        break;
      case K::Release:
        g_ctx.node->effects().stopAll();
        g_ctx.playback->release();
        g_ctx.node->releaseParks();
        break;
      case K::EffectStop: g_ctx.node->effects().stopAll(); break;
      case K::Light: {
        std::vector<uint8_t> ids;
        const char *terr = "";
        if (!parsePathTargets(String(a.target.c_str()), ids, terr)) break;
        for (uint8_t id : ids) {
          FixtureValues v = baseLook(id);
          uint8_t *ch[5] = {&v.dim, &v.r, &v.g, &v.b, &v.w};
          for (int k = 0; k < 5; k++)
            if (a.has[k]) *ch[k] = a.v[k];
          g_ctx.playback->setLight(id, v, a.fadeMs < 0 ? 0 : static_cast<uint32_t>(a.fadeMs));
        }
        break;
      }
    }
  }
}

}  // namespace aether
