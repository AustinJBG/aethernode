#include "console.h"

#include <cctype>
#include <algorithm>
#include <cstdlib>

#include "channel_map.h"
#include "version.h"

namespace aether {

static bool parseLong(const std::string &s, long minV, long maxV, long &out) {
  if (s.empty()) return false;
  char *end = nullptr;
  const long v = strtol(s.c_str(), &end, 0);  // accepts decimal and 0x.. hex
  if (end == s.c_str() || *end != '\0' || v < minV || v > maxV) return false;
  out = v;
  return true;
}

std::vector<std::string> splitWords(const std::string &line) {
  std::vector<std::string> out;
  std::string cur;
  for (char c : line) {
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
      if (!cur.empty()) out.push_back(cur), cur.clear();
    } else {
      cur += c;
    }
  }
  if (!cur.empty()) out.push_back(cur);
  return out;
}

bool parseMeshKey(const std::string &hex, uint8_t out[4]) {
  if (hex.size() != 8) return false;
  for (size_t i = 0; i < 4; i++) {
    unsigned v = 0;
    for (size_t j = 0; j < 2; j++) {
      const char c = static_cast<char>(tolower(static_cast<unsigned char>(hex[i * 2 + j])));
      v <<= 4;
      if (c >= '0' && c <= '9') v |= c - '0';
      else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
      else return false;
    }
    out[i] = static_cast<uint8_t>(v);
  }
  return true;
}

bool parseTargets(const std::string &arg, const std::vector<uint8_t> &allIds, std::vector<uint8_t> &out) {
  out.clear();
  if (arg == "all") {
    out = allIds;
    return !out.empty();
  }
  size_t start = 0;
  while (start <= arg.size()) {
    size_t comma = arg.find(',', start);
    if (comma == std::string::npos) comma = arg.size();
    long v;
    if (!parseLong(arg.substr(start, comma - start), 1, 255, v)) return false;
    out.push_back(static_cast<uint8_t>(v));
    start = comma + 1;
  }
  return !out.empty();
}

void Console::printHelp() {
  log_.write(
      "Commands (<t> = light ID, list like 1,2,5, or 'all'):\n"
      "  on <t> [bri]              on, keeping the bulb's colour (bri 1-127, default 127)\n"
      "  off <t>\n"
      "  bri <t> <1-127>           same as on with a brightness\n"
      "  rgb <t> <r> <g> <b> [bri] colour 0-255 each, bri default 127\n"
      "  white <t> [bri]           white mode (warm+cold LEDs)\n"
      "  dmx <t> <dim> <r> <g> <b> [w]  through the 5-ch fixture map (sends only if changed)\n"
      "  burst <t> <rounds>        throughput: rounds of colour changes, ends GREEN\n"
      "  ramp <t> <ms> [hz]        offered load: brightness ramp at hz per light (default 30)\n"
      "  sweep <t> <rounds> [pause_ms]  burst over a grid of dur/gap values\n"
      "  stop                      abort a running test\n"
      "  verbose on|off            log every queued value in tests\n"
      "  tune [dur|gap|imin|imax|repeat|minint|keep|busy|busygap|tx <v>]  show or set tunables\n"
      "  tune gsend off|<kind>, tune gaddr <0-255>   group send: one packet when all bulbs share a value\n"
      "  lights [<list>]           show or set the 'all' light list (RAM only)\n"
      "  key <8 hex>               set the mesh key: saved on the board at once, never printed\n"
      "  newkey                    make a new mesh key (4 digits): saved on the board, printed ONCE\n"
      "                            (with lights paired, both need the word confirm after them)\n"
      "Pairing (bulbs advertise for a short window after power-up):\n"
      "  scan on|off               listen for unpaired bulbs (logs SEEN / GONE / BACK with timings)\n"
      "  list | clear              unpaired bulbs heard so far | forget them\n"
      "  pair <#> [id]             pair bulb #n from 'list' (next free light ID by default)\n"
      "  pair all                  pair every listed bulb, back to back\n"
      "  autopair on|off           pair each new bulb as soon as it's heard\n"
      "  sniff on|off              log every FastCon advertisement heard (research)\n"
      "Duplicate-command tests:\n"
      "  seq [<0-254>] | seq lock | seq unlock   show/set the sequence number, or freeze it\n"
      "Group command experiment (one packet for a whole group; docs/protocol-notes.md):\n"
      "  gx                        show the layout and the numbered candidates\n"
      "  gx try <#>                use candidate # and send it red\n"
      "  gx kind <0-15> | gx addr <0-255|group> | gx sub <0-15>   set the layout by hand\n"
      "  gx on [bri] | gx off | gx rgb <r> <g> <b> [bri]   send with the layout (3 copies)\n"
      "  status | stats reset | help\n");
}

void Console::printTunables() {
  const BrMeshTunables &t = drv_.tunables();
  const PairingTunables &p = pairing_.tunables();
  log_.printf("tune: dur=%u ms gap=%u ms imin=0x%02x imax=0x%02x (x0.625 ms) repeat=%u minint=%u ms tx=%d advlen=%s keep=%u ms busy=%u ms busygap=%u ms\n",
              t.advDurationMs, t.gapMs, t.advIntervalMin, t.advIntervalMax, t.repeat, t.perLightMinIntervalMs,
              adv_.txPower(), t.advLength == fastcon::AdvLength::Strict ? "strict" : "esphome", t.keepAliveMs, t.busyDurMs, t.busyGapMs);
  if (t.groupSend) log_.printf("group send: on, kind %u addr %u (%lu sent)\n", t.groupKind, t.groupAddr, (unsigned long)drv_.groupSends());
  else log_.printf("group send: off (kind %u addr %u)\n", t.groupKind, t.groupAddr);
  log_.printf("pairing: wake=%lu ms pairms=%lu pairint=%lu ms gonems=%lu group=%u\n", (unsigned long)p.wakeIntervalMs,
              (unsigned long)p.pairDurationMs, (unsigned long)p.pairIntervalMs, (unsigned long)p.goneMs, p.group);
}

void Console::printStatus() {
  const DriverStatus st = drv_.status();
  log_.printf("AetherNode %s | driver %s ready=%s mesh_key=%s seq=%u%s scan=%s\n", AETHER_FW_LABEL, st.name,
              st.ready ? "yes" : "no", drv_.hasMeshKey() ? "set" : "MISSING", drv_.encoder().sequence(),
              drv_.encoder().sequenceLocked() ? " (locked)" : "", pairing_.scanning() ? "on" : "off");
  const Scanner &sc = pairing_.scanner();
  if (sc.scanning() || sc.reportsHeard()) {
    log_.printf("scan: heard=%lu fastcon=%lu dropped=%lu start=%d\n", (unsigned long)sc.reportsHeard(),
                (unsigned long)sc.fastconHeard(), (unsigned long)sc.dropped(), sc.startStatus());
  }
  log_.write("lights:");
  if (lights_.empty()) log_.write(" (none configured)");
  for (uint8_t id : lights_) log_.printf(" %u", id);
  log_.write("\n");
  log_.printf("stats: sends=%lu values=%lu superseded=%lu skipped=%lu errors=%lu queue=%lu max_queue=%lu "
              "lat_ms min/avg/max=%lu/%lu/%lu\n",
              (unsigned long)st.sends, (unsigned long)st.valuesSent, (unsigned long)st.superseded,
              (unsigned long)st.skippedUnchanged, (unsigned long)st.errors, (unsigned long)st.queueDepth,
              (unsigned long)st.maxQueueDepth, (unsigned long)st.latencyMinMs, (unsigned long)st.latencyAvgMs,
              (unsigned long)st.latencyMaxMs);
  printTunables();
}

bool Console::needTargets(const std::vector<std::string> &w, size_t idx, std::vector<uint8_t> &ids) {
  if (w.size() <= idx || !parseTargets(w[idx], lights_, ids)) {
    log_.write(w.size() > idx && w[idx] == "all" ? "ERR no lights configured (see 'lights')\n"
                                                 : "ERR bad light target\n");
    return false;
  }
  return true;
}

void Console::sendAll(const std::vector<uint8_t> &ids, const LightCommand &cmd) {
  if (!drv_.hasMeshKey()) {
    log_.write("ERR no mesh key: fill config/lights.local.json and rebuild, or use 'key'\n");
    return;
  }
  for (uint8_t id : ids) drv_.send(id, cmd, true);
  log_.printf("OK queued %u\n", (unsigned)ids.size());
}

void Console::cmdTune(const std::vector<std::string> &w) {
  if (w.size() == 1) return printTunables();
  if (w.size() != 3) return log_.write("ERR usage: tune <name> <value>\n");
  BrMeshTunables &t = drv_.tunables();
  const std::string &n = w[1];
  long v;
  bool ok = true;
  if (n == "dur") ok = parseLong(w[2], 1, 2000, v) && (t.advDurationMs = (uint16_t)v, true);
  else if (n == "gap") ok = parseLong(w[2], 0, 2000, v) && (t.gapMs = (uint16_t)v, true);
  else if (n == "imin") ok = parseLong(w[2], 0x20, 0x4000, v) && (t.advIntervalMin = (uint16_t)v, true);
  else if (n == "imax") ok = parseLong(w[2], 0x20, 0x4000, v) && (t.advIntervalMax = (uint16_t)v, true);
  else if (n == "repeat") ok = parseLong(w[2], 1, 5, v) && (t.repeat = (uint8_t)v, true);
  else if (n == "minint") ok = parseLong(w[2], 0, 5000, v) && (t.perLightMinIntervalMs = (uint16_t)v, true);
  else if (n == "keep") ok = parseLong(w[2], 0, 60000, v) && (t.keepAliveMs = (uint16_t)v, true);  // until the next settings change
  else if (n == "busy") ok = parseLong(w[2], 0, 2000, v) && (t.busyDurMs = (uint16_t)v, true);  // (O-10; 0 = off, until the next settings change)
  else if (n == "busygap") ok = parseLong(w[2], 0, 2000, v) && (t.busyGapMs = (uint16_t)v, true);  // (0 = gap; until the next settings change)
  else if (n == "gsend") {  // group send (until the next settings change): off, or the kind to use
    if (w[2] == "off") t.groupSend = false;
    else ok = parseLong(w[2], 0, 15, v) && (t.groupKind = (uint8_t)v, t.groupSend = true, true);
  }
  else if (n == "gaddr") ok = parseLong(w[2], 0, 255, v) && (t.groupAddr = (uint8_t)v, true);
  else if (n == "tx") ok = parseLong(w[2], -1, 7, v) && adv_.setTxPower((int)v);
  else if (n == "advlen") {
    if (w[2] == "strict") t.advLength = fastcon::AdvLength::Strict;
    else if (w[2] == "esphome") t.advLength = fastcon::AdvLength::Esphome;
    else ok = false;
  }
  else if (n == "wake") ok = parseLong(w[2], 0, 60000, v) && (pairing_.tunables().wakeIntervalMs = (uint32_t)v, true);
  else if (n == "pairms") ok = parseLong(w[2], 250, 120000, v) && (pairing_.tunables().pairDurationMs = (uint32_t)v, true);
  else if (n == "pairint") ok = parseLong(w[2], 20, 5000, v) && (pairing_.tunables().pairIntervalMs = (uint32_t)v, true);
  else if (n == "gonems") ok = parseLong(w[2], 500, 120000, v) && (pairing_.tunables().goneMs = (uint32_t)v, true);
  else if (n == "group") ok = parseLong(w[2], 0, 255, v) && (pairing_.tunables().group = (uint8_t)v, true);
  else return log_.write("ERR unknown tunable\n");
  if (!ok) return log_.write("ERR bad value\n");
  printTunables();
}

void Console::syncPairedLights() {
  const std::vector<uint8_t> &paired = pairing_.pairedIds();
  for (; pairedSynced_ < paired.size(); pairedSynced_++) {
    const uint8_t id = paired[pairedSynced_];
    if (std::find(lights_.begin(), lights_.end(), id) == lights_.end()) lights_.push_back(id);
  }
}

void Console::cmdPair(const std::vector<std::string> &w) {
  if (!drv_.hasMeshKey()) return log_.write("ERR no mesh key: set one with 'newkey' or 'key' first\n");
  if (w.size() < 2) return log_.write("ERR usage: pair <#> [id] | pair all\n");
  if (w[1] == "all") {
    const size_t n = pairing_.pairAll();
    return log_.printf("OK pairing %u bulbs\n", (unsigned)n);
  }
  long idx, id = pairing_.nextFreeId();
  if (!parseLong(w[1], 0, 1000, idx) || (w.size() > 2 && !parseLong(w[2], 1, 255, id)))
    return log_.write("ERR usage: pair <#> [id]\n");
  if (!pairing_.pair((size_t)idx, (uint8_t)id)) return log_.write("ERR no such bulb in 'list', or that light ID is taken\n");
}

void Console::cmdSeq(const std::vector<std::string> &w) {
  fastcon::Encoder &e = drv_.encoder();
  long v;
  if (w.size() == 2 && w[1] == "lock") e.lockSequence(true);
  else if (w.size() == 2 && w[1] == "unlock") e.lockSequence(false);
  else if (w.size() == 2 && parseLong(w[1], 0, 254, v)) e.setSequence((uint8_t)v);
  else if (w.size() != 1) return log_.write("ERR usage: seq [<0-254> | lock | unlock]\n");
  log_.printf("seq=%u%s\n", e.sequence(), e.sequenceLocked() ? " (locked: every packet uses it)" : "");
}

// Group / broadcast layouts to try on the bulbs. The single-light command is kind 2 with the light
// ID after it; these swap the kind nibble and/or the address. addr -1 = the pairing group (the
// group ID every bulb was given when paired, 'tune group', default 1). Kind 2 with the group ID is
// left out: it is the single command to the light whose ID equals the group ID.
struct GroupCandidate {
  uint8_t kind;
  int16_t addr;
};
static const GroupCandidate kGroupCandidates[] = {
    {4, -1}, {4, 0}, {4, 0xff}, {2, 0}, {2, 0xff}, {3, -1}, {1, -1}, {0, -1},
    {5, -1}, {6, -1}, {8, -1}, {3, 0xff}, {1, 0xff}, {0, 0xff},
};
static constexpr size_t kGroupCandidateCount = sizeof(kGroupCandidates) / sizeof(kGroupCandidates[0]);

uint8_t Console::gxAddr() const {
  return gxAddr_ < 0 ? pairing_.tunables().group : static_cast<uint8_t>(gxAddr_);
}

void Console::printGroup() {
  log_.printf("gx: kind=%u addr=%u%s sub=%u\n", gxKind_, gxAddr(), gxAddr_ < 0 ? " (pairing group)" : "", gxSub_);
  log_.write("candidates (gx try <#>):");
  for (size_t i = 0; i < kGroupCandidateCount; i++) {
    const GroupCandidate &g = kGroupCandidates[i];
    if (g.addr < 0) log_.printf(" %u=kind %u group", (unsigned)(i + 1), g.kind);
    else log_.printf(" %u=kind %u addr %u", (unsigned)(i + 1), g.kind, (unsigned)g.addr);
    log_.write(i + 1 < kGroupCandidateCount ? "," : "\n");
  }
}

// Three copies, each its own packet with its own sequence number, through the raw queue (served
// ahead of light commands)
void Console::sendGroup(const LightCommand &cmd) {
  if (!drv_.hasMeshKey()) return log_.write("ERR no mesh key\n");
  unsigned queued = 0;
  for (int i = 0; i < 3; i++) {
    uint8_t p[fastcon::kPayloadSize];
    if (drv_.encoder().encodeAddressed(gxKind_, gxAddr(), gxSub_, cmd, p) && drv_.sendRaw(p)) queued++;
  }
  log_.printf("OK gx kind=%u addr=%u sub=%u sent %u copies\n", gxKind_, gxAddr(), gxSub_, queued);
}

void Console::cmdGroup(const std::vector<std::string> &w) {
  long a, b, c, d;
  if (w.size() == 1) return printGroup();
  const std::string &s = w[1];
  if (s == "try" && w.size() == 3) {
    if (!parseLong(w[2], 1, (long)kGroupCandidateCount, a)) return log_.write("ERR no such candidate ('gx' lists them)\n");
    gxKind_ = kGroupCandidates[a - 1].kind;
    gxAddr_ = kGroupCandidates[a - 1].addr;  // (sub stays as set: 'gx sub' then 'gx try')
    log_.printf("gx try %ld: ", a);
    return sendGroup(LightCommand::color(127, 255, 0, 0));
  }
  if (w.size() == 3 && (s == "kind" || s == "sub" || s == "addr")) {
    if (s == "addr" && w[2] == "group") gxAddr_ = -1;
    else if (!parseLong(w[2], 0, s == "addr" ? 255 : 15, a)) return log_.write("ERR bad value\n");
    else if (s == "kind") gxKind_ = (uint8_t)a;
    else if (s == "sub") gxSub_ = (uint8_t)a;
    else gxAddr_ = (int16_t)a;
    return printGroup();
  }
  if (s == "off" && w.size() == 2) return sendGroup(LightCommand::off());
  if (s == "on" && w.size() <= 3) {
    a = 127;
    if (w.size() == 3 && !parseLong(w[2], 1, 127, a)) return log_.write("ERR bri 1-127\n");
    return sendGroup(LightCommand::on((uint8_t)a));
  }
  if (s == "rgb" && (w.size() == 5 || w.size() == 6) && parseLong(w[2], 0, 255, a) && parseLong(w[3], 0, 255, b) &&
      parseLong(w[4], 0, 255, c)) {
    d = 127;
    if (w.size() == 6 && !parseLong(w[5], 1, 127, d)) return log_.write("ERR bri 1-127\n");
    return sendGroup(LightCommand::color((uint8_t)d, (uint8_t)a, (uint8_t)b, (uint8_t)c));
  }
  log_.write("ERR usage: gx | gx try <#> | gx kind|addr|sub <v> | gx on [bri] | gx off | gx rgb <r> <g> <b> [bri]\n");
}

void Console::handleLine(const std::string &line) {
  const std::vector<std::string> w = splitWords(line);
  if (w.empty()) return;
  const std::string &c = w[0];
  std::vector<uint8_t> ids;
  long a, b, cc, d;

  if (c == "help" || c == "?") return printHelp();
  if (c == "status") return printStatus();
  if (c == "stats" && w.size() == 2 && w[1] == "reset") {
    drv_.resetStats();
    return log_.write("OK stats reset\n");
  }
  if (c == "tune") return cmdTune(w);
  if (c == "stop") {
    test_.abort();
    drv_.clearQueue();
    return log_.write("OK stopped\n");
  }
  if (c == "verbose" && w.size() == 2) {
    test_.verbose = (w[1] == "on");
    return log_.printf("OK verbose %s\n", test_.verbose ? "on" : "off");
  }
  // A new key replaces the one the paired bulbs answer to, on the board's storage too, and the old
  // one can't be read back: every bulb would have to be reset and paired again. With lights paired
  // it takes the word "confirm". (The help used to call this "RAM only".)
  const bool keyInUse = drv_.hasMeshKey() && !lights_.empty();
  if (c == "key") {
    uint8_t k[4];
    if (w.size() < 2 || w.size() > 3 || !parseMeshKey(w[1], k) || (w.size() == 3 && w[2] != "confirm"))
      return log_.write("ERR usage: key <8 hex characters>\n");
    if (keyInUse && w.size() != 3)
      return log_.printf("ERR %u lights are paired with the key this board has. A new key is saved at once and they stop "
                         "answering until each is reset and paired again. To go ahead: key <8 hex characters> confirm\n",
                         (unsigned)lights_.size());
    drv_.setMeshKey(k);
    return log_.write("OK mesh key set (the board saves it)\n");
  }
  if (c == "seq") return cmdSeq(w);
  if (c == "scan" && w.size() == 2) {
    if (w[1] == "on") return log_.write(pairing_.startScan() ? "OK scanning\n" : "ERR scanner failed to start\n");
    pairing_.stopScan();
    return log_.write("OK scan off\n");
  }
  if (c == "sniff" && w.size() == 2) {
    pairing_.setSniff(w[1] == "on");
    if (pairing_.sniff() && !pairing_.scanning()) pairing_.startScan();
    return log_.printf("OK sniff %s\n", pairing_.sniff() ? "on" : "off");
  }
  if (c == "list") return pairing_.printList();
  if (c == "clear") {
    pairing_.clear();
    return log_.write("OK\n");
  }
  if (c == "pair") return cmdPair(w);
  if (c == "autopair" && w.size() == 2) {
    if (w[1] == "on" && !drv_.hasMeshKey()) return log_.write("ERR no mesh key: 'newkey' or 'key' first\n");
    pairing_.setAutoPair(w[1] == "on");
    if (pairing_.autoPair() && !pairing_.scanning()) pairing_.startScan();
    return log_.printf("OK autopair %s\n", pairing_.autoPair() ? "on" : "off");
  }
  if (c == "newkey") {
    if (keyInUse && !(w.size() == 2 && w[1] == "confirm"))
      return log_.printf("ERR %u lights are paired with the key this board has. A new key is saved at once and they stop "
                         "answering until each is reset and paired again. To go ahead: newkey confirm\n",
                         (unsigned)lights_.size());
    // Four ASCII digits, the form the BR Mesh app uses (known to work)
    uint8_t k[4];
    for (int i = 0; i < 4; i++) k[i] = static_cast<uint8_t>('0' + rnd_() % 10);
    drv_.setMeshKey(k);
    return log_.printf(
        "OK new mesh key %02x%02x%02x%02x (digits %c%c%c%c). Shown ONCE, and saved on this board: keep a "
        "copy (a backup from the Setup page holds it). Losing it means re-pairing every light.\n",
        k[0], k[1], k[2], k[3], k[0], k[1], k[2], k[3]);
  }
  if (c == "lights") {
    if (w.size() == 1) return printStatus();
    std::vector<uint8_t> none;
    if (!parseTargets(w[1], none, ids)) return log_.write("ERR usage: lights 1,2,3\n");
    setLightIds(ids);
    return log_.printf("OK %u lights\n", (unsigned)lights_.size());
  }

  if (test_.running() && c != "status") return log_.write("ERR a test is running ('stop' to abort)\n");

  if (c == "gx") return cmdGroup(w);

  if (c == "on" || c == "bri") {
    if (!needTargets(w, 1, ids)) return;
    a = 127;
    if (w.size() > 2 && !parseLong(w[2], 1, 127, a)) return log_.write("ERR bri 1-127\n");
    if (c == "bri" && w.size() < 3) return log_.write("ERR usage: bri <t> <1-127>\n");
    return sendAll(ids, LightCommand::on((uint8_t)a));
  }
  if (c == "off") {
    if (!needTargets(w, 1, ids)) return;
    return sendAll(ids, LightCommand::off());
  }
  if (c == "rgb") {
    if (!needTargets(w, 1, ids)) return;
    if (w.size() < 5 || !parseLong(w[2], 0, 255, a) || !parseLong(w[3], 0, 255, b) || !parseLong(w[4], 0, 255, cc))
      return log_.write("ERR usage: rgb <t> <r> <g> <b> [bri]\n");
    d = 127;
    if (w.size() > 5 && !parseLong(w[5], 1, 127, d)) return log_.write("ERR bri 1-127\n");
    return sendAll(ids, LightCommand::color((uint8_t)d, (uint8_t)a, (uint8_t)b, (uint8_t)cc));
  }
  if (c == "white") {
    if (!needTargets(w, 1, ids)) return;
    a = 127;
    if (w.size() > 2 && !parseLong(w[2], 1, 127, a)) return log_.write("ERR bri 1-127\n");
    return sendAll(ids, LightCommand::white((uint8_t)a));
  }
  if (c == "dmx") {
    if (!needTargets(w, 1, ids)) return;
    FixtureValues v;
    long vals[5] = {0, 0, 0, 0, 0};
    if (w.size() < 6 || w.size() > 7) return log_.write("ERR usage: dmx <t> <dim> <r> <g> <b> [w]\n");
    for (size_t i = 2; i < w.size(); i++)
      if (!parseLong(w[i], 0, 255, vals[i - 2])) return log_.write("ERR values 0-255\n");
    v.dim = (uint8_t)vals[0], v.r = (uint8_t)vals[1], v.g = (uint8_t)vals[2], v.b = (uint8_t)vals[3];
    v.w = (uint8_t)vals[4];
    if (!drv_.hasMeshKey()) return log_.write("ERR no mesh key\n");
    for (uint8_t id : ids) drv_.setFixture(id, v);
    return log_.write("OK\n");
  }
  if (c == "burst" || c == "sweep") {
    if (!needTargets(w, 1, ids)) return;
    if (w.size() < 3 || !parseLong(w[2], 1, 10000, a)) return log_.printf("ERR usage: %s <t> <rounds>\n", c.c_str());
    if (!drv_.hasMeshKey()) return log_.write("ERR no mesh key\n");
    if (c == "burst") {
      test_.startBurst(ids, (uint16_t)a);
    } else {
      b = 8000;
      if (w.size() > 3 && !parseLong(w[3], 0, 600000, b)) return log_.write("ERR pause_ms\n");
      test_.startSweep(ids, (uint16_t)a, ThroughputTest::defaultGrid(), (uint32_t)b);
    }
    return;
  }
  if (c == "ramp") {
    if (!needTargets(w, 1, ids)) return;
    if (w.size() < 3 || !parseLong(w[2], 100, 600000, a)) return log_.write("ERR usage: ramp <t> <ms> [hz]\n");
    b = 30;
    if (w.size() > 3 && !parseLong(w[3], 1, 200, b)) return log_.write("ERR hz 1-200\n");
    if (!drv_.hasMeshKey()) return log_.write("ERR no mesh key\n");
    test_.startRamp(ids, (uint32_t)a, (uint16_t)b);
    return;
  }
  log_.printf("ERR unknown command '%s' (try 'help')\n", c.c_str());
}

}  // namespace aether
