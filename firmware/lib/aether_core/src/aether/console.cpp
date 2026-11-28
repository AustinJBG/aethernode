#include "console.h"

#include <cctype>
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
      "  tune [dur|gap|imin|imax|repeat|minint|tx <v>]  show or set tunables\n"
      "  lights [<list>]           show or set the 'all' light list (RAM only)\n"
      "  key <8 hex>               set the mesh key (RAM only, never printed)\n"
      "  status | stats reset | help\n");
}

void Console::printTunables() {
  const BrMeshTunables &t = drv_.tunables();
  log_.printf("tune: dur=%u ms gap=%u ms imin=0x%02x imax=0x%02x (x0.625 ms) repeat=%u minint=%u ms tx=%d\n",
              t.advDurationMs, t.gapMs, t.advIntervalMin, t.advIntervalMax, t.repeat, t.perLightMinIntervalMs,
              adv_.txPower());
}

void Console::printStatus() {
  const DriverStatus st = drv_.status();
  log_.printf("AetherNode %s | driver %s ready=%s mesh_key=%s\n", AETHER_FW_VERSION, st.name, st.ready ? "yes" : "no",
              drv_.hasMeshKey() ? "set" : "MISSING");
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
  else if (n == "tx") ok = parseLong(w[2], -1, 7, v) && adv_.setTxPower((int)v);
  else return log_.write("ERR unknown tunable\n");
  if (!ok) return log_.write("ERR bad value\n");
  printTunables();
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
  if (c == "key") {
    uint8_t k[4];
    if (w.size() != 2 || !parseMeshKey(w[1], k)) return log_.write("ERR usage: key <8 hex characters>\n");
    drv_.setMeshKey(k);
    return log_.write("OK mesh key set (RAM only)\n");
  }
  if (c == "lights") {
    if (w.size() == 1) return printStatus();
    std::vector<uint8_t> none;
    if (!parseTargets(w[1], none, ids)) return log_.write("ERR usage: lights 1,2,3\n");
    lights_ = ids;
    return log_.printf("OK %u lights\n", (unsigned)lights_.size());
  }

  if (test_.running() && c != "status") return log_.write("ERR a test is running ('stop' to abort)\n");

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
