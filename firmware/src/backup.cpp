#include "backup.h"

#include "aether/json_alloc.h"

#include <ArduinoJson.h>
#include <esp_random.h>
#include <mbedtls/gcm.h>
#include <mbedtls/md.h>
#include <mbedtls/pkcs5.h>

#include <cstring>
#include <vector>

#include "aether/version.h"

namespace aether {

namespace {

constexpr unsigned kRounds = 10000;
const char *const kSecretKeys[] = {"wifiPass", "apPass", "adminPass", "apiToken", "meshKey", "clusterApPass"};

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

bool deriveKey(const std::string &password, const uint8_t salt[16], uint8_t key[32]) {
  mbedtls_md_context_t md;
  mbedtls_md_init(&md);
  bool ok = mbedtls_md_setup(&md, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1) == 0 &&
            mbedtls_pkcs5_pbkdf2_hmac(&md, reinterpret_cast<const unsigned char *>(password.data()), password.size(), salt,
                                      16, kRounds, 32, key) == 0;
  mbedtls_md_free(&md);
  return ok;
}

}  // namespace

std::string makeBackup(const NodeConfig &cfg, const Show &show, const std::string &password) {
  // "" from either: no memory to write it out in full. No backup is better than one with parts missing.
  const std::string cfgJson = configToJson(cfg, true), showJson = showToJson(show);
  if (cfgJson.empty() || showJson.empty()) return "";
  JsonDocument all;
  if (deserializeJson(all, cfgJson) != DeserializationError::Ok) return "";
  JsonDocument secrets;
  for (const char *k : kSecretKeys)
    if (!all[k].isNull()) {
      secrets[k] = all[k];
      all.remove(k);
    }
  // A document that ran out of memory keeps what fitted and carries on: checked at every copy, or
  // the file that comes out is a valid backup with looks, lights or keys missing, found out when
  // it is restored
  std::string plain;
  if (secrets.overflowed() || !jsonTextOf(secrets, plain)) return "";
  secrets.clear();

  uint8_t salt[16], iv[12], key[32], tag[16];
  esp_fill_random(salt, sizeof(salt));
  esp_fill_random(iv, sizeof(iv));
  if (!deriveKey(password, salt, key)) return "";
  std::vector<uint8_t> enc(plain.size());
  mbedtls_gcm_context gcm;
  mbedtls_gcm_init(&gcm);
  const bool ok = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256) == 0 &&
                  mbedtls_gcm_crypt_and_tag(&gcm, MBEDTLS_GCM_ENCRYPT, plain.size(), iv, sizeof(iv), nullptr, 0,
                                            reinterpret_cast<const unsigned char *>(plain.data()), enc.data(), 16, tag) == 0;
  mbedtls_gcm_free(&gcm);
  memset(key, 0, sizeof(key));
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

bool readBackup(const std::string &json, const std::string &password, NodeConfig &cfg, Show &show, std::string &err) {
  JsonDocument d;
  if (deserializeJson(d, json) != DeserializationError::Ok || d["aethernode"] != "backup") return err = "that file isn't an AetherNode backup", false;
  if ((d["format"] | 0) != 1) return err = "this backup is from a newer AetherNode: update this node first", false;

  // Secrets
  std::vector<uint8_t> salt, iv, tag, data;
  JsonObjectConst s = d["secrets"];
  if (!fromHex(s["salt"], salt) || salt.size() != 16 || !fromHex(s["iv"], iv) || iv.size() != 12 || !fromHex(s["tag"], tag) ||
      tag.size() != 16 || !fromHex(s["data"], data))
    return err = "the backup is damaged", false;
  uint8_t key[32];
  if (!deriveKey(password, salt.data(), key)) return err = "couldn't decrypt the backup", false;
  std::vector<uint8_t> plain(data.size() + 1, 0);
  mbedtls_gcm_context gcm;
  mbedtls_gcm_init(&gcm);
  const bool ok = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256) == 0 &&
                  mbedtls_gcm_auth_decrypt(&gcm, data.size(), iv.data(), iv.size(), nullptr, 0, tag.data(), tag.size(),
                                           data.data(), plain.data()) == 0;
  mbedtls_gcm_free(&gcm);
  memset(key, 0, sizeof(key));
  if (!ok) return err = "wrong backup password", false;
  JsonDocument sec;
  if (deserializeJson(sec, reinterpret_cast<const char *>(plain.data())) != DeserializationError::Ok) return err = "the backup is damaged", false;

  // Settings: the backup's, secrets put back, over defaults (nothing of this node's is kept)
  JsonDocument c;
  c.set(d["config"]);
  for (JsonPairConst kv : sec.as<JsonObjectConst>()) c[kv.key()] = kv.value();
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

}  // namespace aether
