#include "live_key.h"

#include <cstring>

namespace aether {
namespace live_key {

namespace {

const char *const kDiagnostic[] = {
    "ageS",      "agoS",     "allocFails", "apClients",  "artnetPackets", "btQueue",   "btSends",
    "btStartUs", "btStartUsMax", "encodeFails", "framesDropped", "framesIn", "framesOut", "heap",      "heapBlock",
    "heapKB",    "heapMin",  "locateS",    "otherUniverse", "radioFails", "rssi",    "sacnPackets",
    "secondsLeft", "sends",  "seq",        "stackFree", "taskStackFree", "uptimeS",
};

struct Fnv {
  uint32_t h = 2166136261u;
  void add(const void *p, size_t n) {
    const uint8_t *b = static_cast<const uint8_t *>(p);
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 16777619u;
  }
  void tag(char t) { add(&t, 1); }
  void text(const char *s) {
    if (!s) s = "";
    add(s, strlen(s) + 1);  // (with its end: "ab","c" isn't "a","bc")
  }
};

void walk(JsonVariantConst v, Fnv &f) {
  if (v.is<JsonObjectConst>()) {
    f.tag('{');
    for (JsonPairConst kv : v.as<JsonObjectConst>()) {
      if (diagnostic(kv.key().c_str())) continue;
      f.text(kv.key().c_str());
      walk(kv.value(), f);
    }
    f.tag('}');
  } else if (v.is<JsonArrayConst>()) {
    f.tag('[');
    for (JsonVariantConst e : v.as<JsonArrayConst>()) walk(e, f);
    f.tag(']');
  } else if (v.is<const char *>()) {
    f.tag('s');
    f.text(v.as<const char *>());
  } else if (v.is<bool>()) {
    f.tag(v.as<bool>() ? 't' : 'f');
  } else if (v.is<long long>()) {
    const long long n = v.as<long long>();
    f.tag('i');
    f.add(&n, sizeof n);
  } else if (v.is<double>()) {
    const double d = v.as<double>();
    f.tag('d');
    f.add(&d, sizeof d);
  } else {
    f.tag('n');
  }
}

}  // namespace

bool diagnostic(const char *name) {
  if (!name) return false;
  for (const char *d : kDiagnostic)
    if (strcmp(d, name) == 0) return true;
  return false;
}

uint32_t of(JsonVariantConst v) {
  Fnv f;
  walk(v, f);
  return f.h;
}

}  // namespace live_key
}  // namespace aether
