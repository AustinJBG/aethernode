#include "backup_file.h"

#include <ArduinoJson.h>

#include <cstring>
#include <vector>

#include "json_alloc.h"
#include "version.h"

namespace aether {
namespace backup {

namespace {

std::string toHex(const uint8_t *b, size_t n) {
  static const char *h = "0123456789abcdef";
  std::string s;
  s.reserve(n * 2);
  for (size_t i = 0; i < n; i++) s += h[b[i] >> 4], s += h[b[i] & 15];
  return s;
}

bool fromHex(const char *s, std::vector<uint8_t> &out) {
  if (!s) return false;
  const size_t n = strlen(s);
  if (n % 2) return false;
  out.clear();
  auto v = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
  for (size_t i = 0; i < n; i += 2) {
    const int a = v(s[i]), b = v(s[i + 1]);
    if (a < 0 || b < 0) return false;
    out.push_back(static_cast<uint8_t>(a << 4 | b));
  }
  return true;
}

bool endsWith(const char *s, const char *tail) {
  const size_t n = strlen(s), t = strlen(tail);
  return n > t && memcmp(s + n - t, tail, t) == 0;
}

// Moves the secret fields of v (at any depth) into out, at the same place. True if any were.
bool splitInto(JsonVariant v, JsonVariant out) {
  bool any = false;
  if (v.is<JsonObject>()) {
    JsonObject o = v.as<JsonObject>();
    std::vector<std::string> keys;
    for (JsonPair kv : o) keys.push_back(kv.key().c_str());
    for (const std::string &k : keys) {
      JsonVariant c = o[k];
      if (secretName(k.c_str())) {
        out[k] = c;
        o.remove(k);
        any = true;
      } else if (c.is<JsonObject>() || c.is<JsonArray>()) {
        JsonVariant m = out[k].to<JsonVariant>();
        if (splitInto(c, m)) any = true;
        else out.remove(k);
      }
    }
  } else if (v.is<JsonArray>()) {
    // a list of the same length: the secrets of element i at i (null where it has none)
    JsonArray a = v.as<JsonArray>();
    JsonArray m = out.to<JsonArray>();
    for (JsonVariant e : a) {
      JsonVariant slot = m.add<JsonVariant>();
      if (e.is<JsonObject>() || e.is<JsonArray>()) any = splitInto(e, slot) || any;
    }
  }
  return any;
}

// Puts them back
void joinInto(JsonVariant v, JsonVariantConst s) {
  if (s.is<JsonObjectConst>()) {
    for (JsonPairConst kv : s.as<JsonObjectConst>()) {
      JsonVariantConst sv = kv.value();
      JsonVariant here = v[kv.key()];  // (what the readable part has there, not cleared)
      const bool nested = sv.is<JsonObjectConst>() || sv.is<JsonArrayConst>();
      if (nested && (here.is<JsonObject>() || here.is<JsonArray>())) joinInto(here, sv);
      else if (!sv.is<JsonArrayConst>()) v[kv.key()] = sv;  // (a list's secrets need the list)
    }
  } else if (s.is<JsonArrayConst>() && v.is<JsonArray>()) {
    JsonArray a = v.as<JsonArray>();
    size_t i = 0;
    for (JsonVariantConst e : s.as<JsonArrayConst>()) {
      if (i >= a.size()) break;
      if (!e.isNull()) joinInto(a[i], e);
      i++;
    }
  }
}

}  // namespace

bool secretName(const char *field) {
  return endsWith(field, "Key") || endsWith(field, "Pass") || endsWith(field, "Token");
}

std::string make(const NodeConfig &cfg, const Show &show, const std::string &password, Cipher &cipher) {
  // "" from either: no memory to write it out in full. No backup is better than one with parts missing.
  const std::string cfgJson = configToJson(cfg, true), showJson = showToJson(show);
  if (cfgJson.empty() || showJson.empty()) return "";
  JsonDocument all;
  if (deserializeJson(all, cfgJson) != DeserializationError::Ok) return "";
  JsonDocument secrets;
  splitInto(all.as<JsonVariant>(), secrets.to<JsonObject>());
  // A document that ran out of memory keeps what fitted and carries on: checked at every copy, or
  // the file that comes out is a valid backup with looks, lights or keys missing, found out when
  // it is restored
  std::string plain;
  if (all.overflowed() || secrets.overflowed() || !jsonTextOf(secrets, plain)) return "";
  secrets.clear();

  uint8_t salt[16], iv[12], tag[16];
  cipher.random(salt, sizeof(salt));
  cipher.random(iv, sizeof(iv));
  std::vector<uint8_t> enc(plain.size());
  const bool ok = cipher.seal(password, salt, iv, reinterpret_cast<const uint8_t *>(plain.data()), plain.size(), enc.data(), tag);
  std::fill(plain.begin(), plain.end(), '\0');
  if (!ok) return "";

  JsonDocument d;
  d["aethernode"] = "backup";
  d["format"] = 1;
  d["firmware"] = AETHER_FW_LABEL;
  d["name"] = cfg.name;
  d["config"] = all;
  all.clear();  // (copied: its memory is wanted for the show)
  {
    JsonDocument sh;
    if (deserializeJson(sh, showJson) != DeserializationError::Ok || sh.overflowed()) return "";
    d["show"] = sh;
  }
  JsonObject s = d["secrets"].to<JsonObject>();
  s["salt"] = toHex(salt, sizeof(salt));
  s["iv"] = toHex(iv, sizeof(iv));
  s["tag"] = toHex(tag, sizeof(tag));
  s["data"] = toHex(enc.data(), enc.size());
  std::string out;
  if (d.overflowed() || !jsonTextOf(d, out)) return "";
  return out;
}

bool read(const std::string &json, const std::string &password, NodeConfig &cfg, Show &show, std::string &err,
          Cipher &cipher) {
  JsonDocument d;
  if (deserializeJson(d, json) != DeserializationError::Ok || d["aethernode"] != "backup") return err = "that file isn't an AetherNode backup", false;
  if ((d["format"] | 0) != 1) return err = "this backup is from a newer AetherNode: update this node first", false;

  // Secrets
  std::vector<uint8_t> salt, iv, tag, data;
  JsonObjectConst s = d["secrets"];
  if (!fromHex(s["salt"], salt) || salt.size() != 16 || !fromHex(s["iv"], iv) || iv.size() != 12 || !fromHex(s["tag"], tag) ||
      tag.size() != 16 || !fromHex(s["data"], data))
    return err = "the backup is damaged", false;
  std::vector<uint8_t> plain(data.size() + 1, 0);
  if (!cipher.open(password, salt.data(), iv.data(), data.data(), data.size(), tag.data(), plain.data()))
    return err = "wrong backup password", false;
  JsonDocument sec;
  const DeserializationError e = deserializeJson(sec, reinterpret_cast<const char *>(plain.data()));
  std::fill(plain.begin(), plain.end(), 0);
  if (e != DeserializationError::Ok) return err = "the backup is damaged", false;

  // Settings: the backup's, secrets put back, over defaults (nothing of this node's is kept)
  JsonDocument c;
  c.set(d["config"]);
  joinInto(c.as<JsonVariant>(), sec.as<JsonVariantConst>());
  // (the same on the way back: settings with part of the light list missing must not be stored)
  std::string cjson;
  if (c.overflowed() || !jsonTextOf(c, cjson)) return err = "not enough free memory to restore just now: try again", false;
  c.clear();
  NodeConfig next;
  if (!applyConfigJson(cjson, next, err)) return err = "settings in the backup: " + err, false;
  // The JSON can't express "no admin password" over a default, so carry it explicitly
  next.adminPass = sec["adminPass"] | "";

  std::string sjson;
  if (!jsonTextOf(d["show"], sjson)) return err = "not enough free memory to restore just now: try again", false;
  Show nshow;
  if (!showFromJson(sjson, nshow, err)) return err = "scenes and cues in the backup: " + err, false;

  cfg = next;
  show = nshow;
  return true;
}

}  // namespace backup
}  // namespace aether
