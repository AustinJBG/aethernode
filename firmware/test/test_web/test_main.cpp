// What keeps a slow or silent web client from holding the main loop: the live-update handshake
// collected as it arrives, and requests held back until they're complete.
#include <unity.h>

#include <cstring>
#include <string>

#include "aether/api_args.h"
#include "aether/live_key.h"
#include "aether/web_guard.h"

using namespace aether;
using namespace aether::web_guard;

void setUp() {}
void tearDown() {}

static const char kWsRequest[] =
    "GET / HTTP/1.1\r\nHost: 10.0.20.207:81\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
    "Sec-WebSocket-Key: AAAAAAAAAAAAAAAAAAAAAA==\r\nSec-WebSocket-Version: 13\r\n\r\n";

// A connection that sends nothing, or only part of its request, is never "ready": web.cpp keeps
// asking each loop pass and drops it at kWsHandshakeMs. (It used to wait on it, for 400 s.)
static void test_ws_silent_or_partial_is_not_ready() {
  std::string head, key;
  TEST_ASSERT_TRUE(wsFeed(head, "", 0, key) == Ws::More);
  TEST_ASSERT_TRUE(wsFeed(head, "GET / HTTP/1.1\r\n", 16, key) == Ws::More);
  TEST_ASSERT_TRUE(wsFeed(head, "Sec-WebSocket-Key: AAAAAAAAAAAAAAAAAAAAAA==\r\n", 45, key) == Ws::More);
  TEST_ASSERT_TRUE(key.empty());
}

static void test_ws_whole_request_gives_the_key() {
  std::string head, key;
  TEST_ASSERT_TRUE(wsFeed(head, kWsRequest, strlen(kWsRequest), key) == Ws::Ready);
  TEST_ASSERT_EQUAL_STRING("AAAAAAAAAAAAAAAAAAAAAA==", key.c_str());
}

// The same request a byte at a time (a weak link): ready on the last byte, not before
static void test_ws_byte_at_a_time() {
  std::string head, key;
  const size_t n = strlen(kWsRequest);
  for (size_t i = 0; i + 1 < n; i++) TEST_ASSERT_TRUE(wsFeed(head, kWsRequest + i, 1, key) == Ws::More);
  TEST_ASSERT_TRUE(wsFeed(head, kWsRequest + n - 1, 1, key) == Ws::Ready);
  TEST_ASSERT_EQUAL_STRING("AAAAAAAAAAAAAAAAAAAAAA==", key.c_str());
}

static void test_ws_header_name_any_case_and_bare_newlines() {
  std::string head, key;
  const char *r = "GET / HTTP/1.1\nsec-websocket-KEY:   abcDEF123+/=  \n\n";
  TEST_ASSERT_TRUE(wsFeed(head, r, strlen(r), key) == Ws::Ready);
  TEST_ASSERT_EQUAL_STRING("abcDEF123+/=", key.c_str());
}

static void test_ws_bad_requests() {
  std::string head, key;
  const char *noKey = "GET / HTTP/1.1\r\nHost: x\r\n\r\n";
  TEST_ASSERT_TRUE(wsFeed(head, noKey, strlen(noKey), key) == Ws::Bad);

  head.clear();
  const char *junkKey = "GET / HTTP/1.1\r\nSec-WebSocket-Key: <script>\r\n\r\n";
  TEST_ASSERT_TRUE(wsFeed(head, junkKey, strlen(junkKey), key) == Ws::Bad);

  // Never-ending header: refused once it's past the limit, and it stops growing
  head.clear();
  const std::string filler(300, 'a');
  Ws r = Ws::More;
  for (int i = 0; i < 10 && r == Ws::More; i++) r = wsFeed(head, filler.data(), filler.size(), key);
  TEST_ASSERT_TRUE(r == Ws::Bad);
  TEST_ASSERT_TRUE(head.size() <= kWsMaxHeader + 1);
}

// ---- HTTP requests ---------------------------------------------------------------------------------

// What the gate says to the bytes seen so far, for a sender allowed `lim`
static Gate gate(const std::string &seen, size_t available, const Limits &lim = Limits(), int *st = nullptr) {
  int status = 0;
  const Head h = readHead(seen.data(), seen.size());
  const Gate g = requestGate(h, seen.size(), available, lim, status);
  if (st) *st = status;
  return g;
}
static Limits mayUpload() {
  Limits l;
  l.form = l.formOnly = true;
  return l;
}
static Limits maySendBig(size_t max) {
  Limits l;
  l.maxBody = max;
  return l;
}

static void test_gate_get_is_parsed_once_its_header_is_in() {
  const std::string get = "GET /api/status HTTP/1.1\r\nHost: node\r\n\r\n";
  TEST_ASSERT_TRUE(gate(get, get.size()) == Gate::Parse);
  TEST_ASSERT_TRUE(gate(get.substr(0, 20), 20) == Gate::WaitHead);  // the rest is still coming
  TEST_ASSERT_TRUE(gate(get.substr(0, get.size() - 1), get.size() - 1) == Gate::WaitHead);
}

// A-50: a read through a name from the public DNS (DNS rebinding) is refused; the node's address,
// a bare name and a local name are not, and nor is a captive-portal check outside /api/
static void test_gate_refuses_a_public_name_for_the_api() {
  const auto req = [](const char *path, const char *host) {
    return std::string("GET ") + path + " HTTP/1.1\r\nHost: " + host + "\r\n\r\n";
  };
  int st = 0;
  const std::string evil = req("/api/token", "rebind.example.com");
  TEST_ASSERT_TRUE(gate(evil, evil.size(), Limits(), &st) == Gate::Refuse);
  TEST_ASSERT_EQUAL(421, st);
  st = 0;
  TEST_ASSERT_TRUE(heldGate(readHead(evil.data(), evil.size()), evil.size(), st) == Gate::Refuse);
  TEST_ASSERT_EQUAL(421, st);
  for (const char *ok : {"10.0.20.207", "10.0.20.207:80", "aethernode-1a2b", "aethernode-1a2b.local", "stage.lan"}) {
    const std::string r = req("/api/status", ok);
    TEST_ASSERT_TRUE_MESSAGE(gate(r, r.size()) == Gate::Parse, ok);
  }
  const std::string portal = req("/generate_204", "connectivitycheck.gstatic.com");
  TEST_ASSERT_TRUE(gate(portal, portal.size()) == Gate::Parse);
  const std::string noHost = "GET /api/status HTTP/1.0\r\n\r\n";  // (HTTP/1.0 sends none)
  TEST_ASSERT_TRUE(gate(noHost, noHost.size()) == Gate::Parse);
}

// The case that froze shows: the header arrived, the body didn't (the tablet went out of range).
// The server would wait 5 s for it with the lights stopped; now it isn't handed the request.
static void test_gate_waits_for_a_small_body() {
  const std::string head = "POST /api/master HTTP/1.1\r\nContent-Type: application/json\r\nContent-Length: 13\r\n\r\n";
  TEST_ASSERT_TRUE(gate(head, head.size()) == Gate::WaitBody);
  TEST_ASSERT_TRUE(gate(head + "{\"level\"", head.size() + 8) == Gate::WaitBody);
  TEST_ASSERT_TRUE(gate(head + "{\"level\":0.5}", head.size() + 13) == Gate::Parse);
  // Lower-case header name, as some clients send it
  const std::string lower = "POST /api/master HTTP/1.1\r\ncontent-length: 13\r\n\r\n";
  TEST_ASSERT_TRUE(gate(lower, lower.size()) == Gate::WaitBody);
  // Just inside the window: still waited for
  const std::string fits = "POST /api/show HTTP/1.1\r\nContent-Length: 4000\r\n\r\n";
  TEST_ASSERT_TRUE(gate(fits, fits.size()) == Gate::WaitBody);
}

static void test_gate_post_with_no_body_is_parsed() {
  const std::string a = "POST /api/cue/go HTTP/1.1\r\nHost: node\r\n\r\n";
  TEST_ASSERT_TRUE(gate(a, a.size()) == Gate::Parse);
  const std::string b = "POST /api/cue/go HTTP/1.1\r\nContent-Length: 0\r\n\r\n";
  TEST_ASSERT_TRUE(gate(b, b.size()) == Gate::Parse);
}

// One request with no login crashed the node: a POST to the firmware route that isn't a form
// upload makes the server call the upload code with no upload behind it. And a form sent to any
// other route put the server's form reader in a loop that never ends. A form is now only read at
// the firmware route, from someone allowed to update, and that route takes nothing else.
static void test_gate_form_upload_only_where_it_is_allowed() {
  int st = 0;
  const std::string upload = "POST /api/update HTTP/1.1\r\nContent-Type: multipart/form-data; boundary=x\r\nContent-Length: 1671104\r\n\r\n";
  TEST_ASSERT_TRUE(gate(upload, upload.size(), mayUpload()) == Gate::Parse);
  // not logged in: refused before any of it is read, with what web.cpp says the reason is
  Limits notIn;
  notIn.formOnly = true;
  notIn.denied = 401;
  TEST_ASSERT_TRUE(gate(upload, upload.size(), notIn, &st) == Gate::Refuse);
  TEST_ASSERT_EQUAL(401, st);
  // the crash: no body at all, a plain body, a urlencoded one
  const std::string bare = "POST /api/update HTTP/1.1\r\nHost: node\r\n\r\n";
  TEST_ASSERT_TRUE(gate(bare, bare.size(), mayUpload(), &st) == Gate::Refuse);
  TEST_ASSERT_EQUAL(415, st);
  TEST_ASSERT_TRUE(gate(bare, bare.size(), notIn) == Gate::Refuse);
  const std::string raw = "POST /api/update HTTP/1.1\r\nContent-Type: application/octet-stream\r\nContent-Length: 4\r\n\r\nabcd";
  TEST_ASSERT_TRUE(gate(raw, raw.size(), mayUpload()) == Gate::Refuse);
  const std::string enc = "POST /api/update HTTP/1.1\r\nContent-Type: application/x-www-form-urlencoded\r\nContent-Length: 3\r\n\r\na=1";
  TEST_ASSERT_TRUE(gate(enc, enc.size(), mayUpload()) == Gate::Refuse);
  // the endless loop: a complete little form on a route that takes none (any route but the firmware's)
  const std::string form = "POST /api/master HTTP/1.1\r\nContent-Type: multipart/form-data; boundary=b\r\nContent-Length: 5\r\n\r\n--b\r\n";
  TEST_ASSERT_TRUE(gate(form, form.size(), Limits(), &st) == Gate::Refuse);
  TEST_ASSERT_EQUAL(415, st);
  const std::string shout = "POST /api/master HTTP/1.1\r\nCONTENT-TYPE: Multipart/Form-Data; boundary=b\r\n\r\n";
  TEST_ASSERT_TRUE(gate(shout, shout.size()) == Gate::Refuse);
  // a preflight for the upload is an ordinary request
  const std::string opt = "OPTIONS /api/update HTTP/1.1\r\nOrigin: http://10.0.0.5\r\n\r\n";
  TEST_ASSERT_TRUE(gate(opt, opt.size()) == Gate::Parse);
}

// A body that can't sit in the socket's buffer is read by the server as it comes, 5 s a gap. That
// is only done for the routes that take one, for someone allowed to use them; anyone else could
// hold the node with "Content-Length: 5000" and nothing after it.
static void test_gate_large_body_only_where_it_is_allowed() {
  int st = 0;
  const std::string claim = "POST /api/master HTTP/1.1\r\nContent-Length: 5000\r\n\r\n";
  TEST_ASSERT_TRUE(gate(claim, claim.size(), Limits(), &st) == Gate::Refuse);
  TEST_ASSERT_EQUAL(413, st);
  const std::string show = "POST /api/show?base=7 HTTP/1.1\r\nContent-Type: application/json\r\nContent-Length: 30000\r\n\r\n";
  TEST_ASSERT_TRUE(gate(show, show.size(), maySendBig(131072)) == Gate::Parse);
  Limits notIn;
  notIn.denied = 401;
  TEST_ASSERT_TRUE(gate(show, show.size(), notIn, &st) == Gate::Refuse);
  TEST_ASSERT_EQUAL(401, st);
  TEST_ASSERT_TRUE(gate(show, show.size(), maySendBig(20000), &st) == Gate::Refuse);  // over that route's limit
  TEST_ASSERT_EQUAL(413, st);
  const std::string huge = "POST /api/show HTTP/1.1\r\nContent-Length: 99999999999999999999\r\n\r\n";
  TEST_ASSERT_TRUE(gate(huge, huge.size(), maySendBig(131072), &st) == Gate::Refuse);
  TEST_ASSERT_EQUAL(413, st);
}

// What the gate can't judge is refused or left to time out, never handed to the server: it would
// read a header for as long as bytes kept coming, and it believes the LAST of a header given twice.
static void test_gate_refuses_what_it_cannot_judge() {
  int st = 0;
  // more header than the first packet holds: collected (heldGate), never handed over as it is
  const std::string longHead = "GET / HTTP/1.1\r\nCookie: " + std::string(kPeek, 'c');
  TEST_ASSERT_TRUE(gate(longHead.substr(0, kPeek), 3000, Limits(), &st) == Gate::WaitHead);
  // bare newlines: the server's parser would wait a second at a time for the returns
  const std::string bareLf = "GET / HTTP/1.1\nHost: node\n\n";
  TEST_ASSERT_TRUE(gate(bareLf, bareLf.size()) == Gate::WaitHead);
  const std::string twoLengths = "POST /api/master HTTP/1.1\r\nContent-Length: 5\r\nContent-Length: 5000\r\n\r\nabcde";
  TEST_ASSERT_TRUE(gate(twoLengths, twoLengths.size(), Limits(), &st) == Gate::Refuse);
  TEST_ASSERT_EQUAL(400, st);
  const std::string twoTypes = "POST /api/master HTTP/1.1\r\nContent-Type: application/json\r\ncontent-type: multipart/form-data; boundary=b\r\n\r\n";
  TEST_ASSERT_TRUE(gate(twoTypes, twoTypes.size()) == Gate::Refuse);
  const std::string words = "POST /api/master HTTP/1.1\r\nContent-Length: abc\r\n\r\n";
  TEST_ASSERT_TRUE(gate(words, words.size(), Limits(), &st) == Gate::Refuse);
  TEST_ASSERT_EQUAL(400, st);
  const std::string signedLen = "POST /api/master HTTP/1.1\r\nContent-Length: -1\r\n\r\n";
  TEST_ASSERT_TRUE(gate(signedLen, signedLen.size()) == Gate::Refuse);
  const std::string noLine = "NONSENSE\r\nHost: node\r\n\r\n";
  TEST_ASSERT_TRUE(gate(noLine, noLine.size()) == Gate::Refuse);
}

static void test_head_is_read() {
  const std::string r = "POST /api/show?base=12&x=1 HTTP/1.1\r\nHost: 10.0.0.7\r\nOrigin: http://10.0.0.7\r\nauthorization:  Basic abc=\r\n"
                        "Content-Type: application/json\r\nContent-Length: 12\r\n\r\n{\"scenes\":[]}";
  const Head h = readHead(r.data(), r.size());
  TEST_ASSERT_TRUE(h.complete);
  TEST_ASSERT_FALSE(h.bad);
  TEST_ASSERT_EQUAL_STRING("POST", h.method.c_str());
  TEST_ASSERT_EQUAL_STRING("/api/show", h.path.c_str());
  TEST_ASSERT_EQUAL_STRING("base=12&x=1", h.query.c_str());
  TEST_ASSERT_EQUAL_STRING("10.0.0.7", h.host.c_str());
  TEST_ASSERT_EQUAL_STRING("http://10.0.0.7", h.origin.c_str());
  TEST_ASSERT_EQUAL_STRING("Basic abc=", h.authorization.c_str());
  TEST_ASSERT_TRUE(h.hasLength);
  TEST_ASSERT_EQUAL(12, h.length);
  TEST_ASSERT_FALSE(h.form);
  TEST_ASSERT_EQUAL(r.size() - 13, h.headLen);
  // a header only counts at the start of a line (the body, or another header's value, isn't one)
  const std::string inValue = "GET / HTTP/1.1\r\nX-Note: Content-Length: 9000\r\n\r\n";
  TEST_ASSERT_FALSE(readHead(inValue.data(), inValue.size()).hasLength);
  TEST_ASSERT_FALSE(readHead(r.data(), 30).complete);
}

// A controller that writes its request a line at a time: the header arrives in several packets,
// and the gate (which sees the first) can't judge it. Before 0.19.20 it ran 2 s late; 0.19.20
// dropped it. It is collected and served once whole, with the same limits as any small request.
static void test_a_request_that_arrives_in_pieces() {
  const std::string whole = "POST /api/cue/go?list=2 HTTP/1.1\r\nHost: 10.0.0.7\r\nContent-Type: application/json\r\nContent-Length: 9\r\n\r\n{\"a\":123}";
  int st = 0;
  for (size_t have = 1; have < whole.size(); have++) {
    const Head h = readHead(whole.data(), have);
    const Gate g = heldGate(h, have, st);
    TEST_ASSERT_TRUE(g == Gate::WaitHead || g == Gate::WaitBody);  // never served short
  }
  const Head h = readHead(whole.data(), whole.size());
  TEST_ASSERT_TRUE(heldGate(h, whole.size(), st) == Gate::Parse);
  TEST_ASSERT_TRUE(h.json);
  TEST_ASSERT_FALSE(h.encoded);
  TEST_ASSERT_FALSE(h.mark);
  const auto hs = headers(whole.data(), h.headLen);
  TEST_ASSERT_EQUAL(3, static_cast<int>(hs.size()));  // not the request line, not the blank line
  TEST_ASSERT_EQUAL_STRING("Host", hs[0].first.c_str());
  TEST_ASSERT_EQUAL_STRING("10.0.0.7", hs[0].second.c_str());
  TEST_ASSERT_EQUAL_STRING("Content-Length", hs[2].first.c_str());
  TEST_ASSERT_EQUAL_STRING("9", hs[2].second.c_str());
  // what it won't take this way: an upload, anything over the window, a header with no end
  const std::string form = "POST /api/update HTTP/1.1\r\nContent-Type: multipart/form-data; boundary=b\r\n\r\n";
  TEST_ASSERT_TRUE(heldGate(readHead(form.data(), form.size()), form.size(), st) == Gate::Refuse);
  TEST_ASSERT_EQUAL(415, st);
  const std::string big = "POST /api/show HTTP/1.1\r\nContent-Length: 5000\r\n\r\n";
  TEST_ASSERT_TRUE(heldGate(readHead(big.data(), big.size()), big.size(), st) == Gate::Refuse);
  TEST_ASSERT_EQUAL(413, st);
  const std::string endless = "GET / HTTP/1.1\r\nCookie: " + std::string(kWindow, 'c');
  TEST_ASSERT_TRUE(heldGate(readHead(endless.data(), endless.size()), endless.size(), st) == Gate::Refuse);
  TEST_ASSERT_EQUAL(431, st);
  const std::string twice = "POST /api/master HTTP/1.1\r\nContent-Length: 1\r\nContent-Length: 9\r\n\r\n1";
  TEST_ASSERT_TRUE(heldGate(readHead(twice.data(), twice.size()), twice.size(), st) == Gate::Refuse);
  // a header up to the window is fine here (the gate's one-packet limit doesn't apply)
  const std::string longer = "GET / HTTP/1.1\r\nCookie: " + std::string(2000, 'c') + "\r\n\r\n";
  TEST_ASSERT_TRUE(heldGate(readHead(longer.data(), longer.size()), longer.size(), st) == Gate::Parse);
  // the other things the head says about how it was sent
  const std::string marked = "POST /api/update HTTP/1.1\r\nx-aethernode: 1\r\nContent-Type: application/x-www-form-urlencoded\r\n\r\n";
  const Head m = readHead(marked.data(), marked.size());
  TEST_ASSERT_TRUE(m.mark);
  TEST_ASSERT_TRUE(m.encoded);
  TEST_ASSERT_FALSE(m.json);
}

// A request that hasn't all arrived waits, then is closed: it is never handed to the server (which
// would wait on it with the lights stopped). 0.19.12 still handed over a header that was
// incomplete after 2 s.
static void test_what_the_gate_leads_to() {
  TEST_ASSERT_TRUE(gateAct(Gate::Parse, 0) == Act::Serve);
  TEST_ASSERT_TRUE(gateAct(Gate::Parse, 999999) == Act::Serve);
  TEST_ASSERT_TRUE(gateAct(Gate::Refuse, 0) == Act::Refuse);
  for (Gate g : {Gate::WaitHead, Gate::WaitBody}) {
    TEST_ASSERT_TRUE(gateAct(g, 0) == Act::Wait);
    TEST_ASSERT_TRUE(gateAct(g, kRequestMs - 1) == Act::Wait);
    TEST_ASSERT_TRUE(gateAct(g, kRequestMs) == Act::Close);
    TEST_ASSERT_TRUE(gateAct(g, 600000) == Act::Close);
  }
}

// A-83: the live connection gives its Origin, and only a node's own page (or no page) may open it
static void test_ws_origin() {
  const std::string req = std::string("GET / HTTP/1.1\r\nHost: 10.0.20.207:81\r\nOrigin: http://evil.example\r\n") +
                          "Sec-WebSocket-Key: AAAAAAAAAAAAAAAAAAAAAA==\r\n\r\n";
  std::string head, key, origin = "x", host;
  TEST_ASSERT_TRUE(wsFeed(head, req.data(), req.size(), key, &origin, &host) == Ws::Ready);
  TEST_ASSERT_EQUAL_STRING("http://evil.example", origin.c_str());
  TEST_ASSERT_EQUAL_STRING("10.0.20.207:81", host.c_str());
  TEST_ASSERT_FALSE(wsOriginAllowed(origin, host));
  TEST_ASSERT_TRUE(wsOriginAllowed("", host));
  TEST_ASSERT_TRUE(wsOriginAllowed("http://10.0.20.207", host));           // its own page
  TEST_ASSERT_TRUE(wsOriginAllowed("http://10.0.20.165", host));           // another node's
  TEST_ASSERT_TRUE(wsOriginAllowed("http://aethernode-aa34.lan", "aethernode-aa34.lan:81"));  // its own, by a router's name
  TEST_ASSERT_FALSE(wsOriginAllowed("http://10.evil.example", host));
  TEST_ASSERT_FALSE(wsOriginAllowed("http://show.example.com", "show.example.com:81"));  // a public name pointed at it
  head.clear(), origin = "x";
  TEST_ASSERT_TRUE(wsFeed(head, kWsRequest, sizeof(kWsRequest) - 1, key, &origin) == Ws::Ready);
  TEST_ASSERT_EQUAL_STRING("", origin.c_str());  // none sent
}

// A-85: the values a request gives. "true" is 1 (it read as 0, so ?on=true turned Blackout off);
// words and numbers that aren't are refused, not read as 0
static void test_request_values() {
  double v = -1;
  TEST_ASSERT_TRUE(api_args::number("true", v));
  TEST_ASSERT_TRUE(v == 1);
  TEST_ASSERT_TRUE(api_args::number("ON", v));
  TEST_ASSERT_TRUE(v == 1);
  TEST_ASSERT_TRUE(api_args::number("false", v));
  TEST_ASSERT_TRUE(v == 0);
  TEST_ASSERT_TRUE(api_args::number("off", v));
  TEST_ASSERT_TRUE(v == 0);
  TEST_ASSERT_TRUE(api_args::number("0.5", v));
  TEST_ASSERT_TRUE(v == 0.5);
  TEST_ASSERT_TRUE(api_args::number(" 128 ", v));
  TEST_ASSERT_TRUE(v == 128);
  v = 7;
  TEST_ASSERT_FALSE(api_args::number("abc", v));
  TEST_ASSERT_FALSE(api_args::number("nan", v));
  TEST_ASSERT_FALSE(api_args::number("inf", v));
  TEST_ASSERT_FALSE(api_args::number("0.5x", v));
  TEST_ASSERT_FALSE(api_args::number("", v));
  TEST_ASSERT_FALSE(api_args::number(nullptr, v));
  TEST_ASSERT_TRUE(v == 7);  // untouched when refused
}

// O-08: the live status is keyed without its counters: a status that differs only in packets,
// memory, signal or ages is the same; one with a level, a cue or a master moved is not
static uint32_t keyOf(const char *json) {
  JsonDocument d;
  TEST_ASSERT_TRUE(deserializeJson(d, json) == DeserializationError::Ok);
  return live_key::of(d.as<JsonVariantConst>());
}

static void test_live_key() {
  const uint32_t a = keyOf("{\"master\":0.5,\"heap\":40000,\"rssi\":-60,\"uptimeS\":10,\"sacnPackets\":5,"
                           "\"sources\":[{\"name\":\"desk\",\"ageS\":1,\"priority\":100}],\"playback\":{\"lists\":[{\"id\":1,\"cue\":2,\"pct\":40}]}}");
  TEST_ASSERT_EQUAL_UINT32(a, keyOf("{\"master\":0.5,\"heap\":39000,\"rssi\":-61,\"uptimeS\":11,\"sacnPackets\":99,"
                                    "\"sources\":[{\"name\":\"desk\",\"ageS\":2,\"priority\":100}],\"playback\":{\"lists\":[{\"id\":1,\"cue\":2,\"pct\":40}]}}"));
  TEST_ASSERT_NOT_EQUAL(a, keyOf("{\"master\":0.6,\"heap\":40000,\"rssi\":-60,\"uptimeS\":10,\"sacnPackets\":5,"
                                 "\"sources\":[{\"name\":\"desk\",\"ageS\":1,\"priority\":100}],\"playback\":{\"lists\":[{\"id\":1,\"cue\":2,\"pct\":40}]}}"));
  TEST_ASSERT_NOT_EQUAL(a, keyOf("{\"master\":0.5,\"heap\":40000,\"rssi\":-60,\"uptimeS\":10,\"sacnPackets\":5,"
                                 "\"sources\":[{\"name\":\"desk\",\"ageS\":1,\"priority\":100}],\"playback\":{\"lists\":[{\"id\":1,\"cue\":3,\"pct\":40}]}}"));
  TEST_ASSERT_NOT_EQUAL(a, keyOf("{\"master\":0.5,\"heap\":40000,\"rssi\":-60,\"uptimeS\":10,\"sacnPackets\":5,"
                                 "\"sources\":[],\"playback\":{\"lists\":[{\"id\":1,\"cue\":2,\"pct\":40}]}}"));
  // a fade's progress is on stage; a name moved between fields is not the same document
  TEST_ASSERT_NOT_EQUAL(keyOf("{\"pct\":40}"), keyOf("{\"pct\":41}"));
  TEST_ASSERT_NOT_EQUAL(keyOf("{\"a\":\"bc\"}"), keyOf("{\"ab\":\"c\"}"));
  TEST_ASSERT_NOT_EQUAL(keyOf("{\"on\":true}"), keyOf("{\"on\":false}"));
  TEST_ASSERT_TRUE(live_key::diagnostic("heap") && !live_key::diagnostic("master"));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_ws_silent_or_partial_is_not_ready);
  RUN_TEST(test_ws_whole_request_gives_the_key);
  RUN_TEST(test_ws_byte_at_a_time);
  RUN_TEST(test_ws_header_name_any_case_and_bare_newlines);
  RUN_TEST(test_ws_bad_requests);
  RUN_TEST(test_gate_get_is_parsed_once_its_header_is_in);
  RUN_TEST(test_gate_refuses_a_public_name_for_the_api);
  RUN_TEST(test_gate_waits_for_a_small_body);
  RUN_TEST(test_gate_post_with_no_body_is_parsed);
  RUN_TEST(test_gate_form_upload_only_where_it_is_allowed);
  RUN_TEST(test_gate_large_body_only_where_it_is_allowed);
  RUN_TEST(test_gate_refuses_what_it_cannot_judge);
  RUN_TEST(test_head_is_read);
  RUN_TEST(test_a_request_that_arrives_in_pieces);
  RUN_TEST(test_what_the_gate_leads_to);
  RUN_TEST(test_request_values);
  RUN_TEST(test_ws_origin);
  RUN_TEST(test_live_key);
  return UNITY_END();
}
