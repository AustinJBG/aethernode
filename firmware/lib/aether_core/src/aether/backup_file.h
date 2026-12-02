// The backup file (SPEC "System"): one JSON file with the node's settings, lights, looks and cues,
// so a spare node can take over. Every secret goes in encrypted with a password the user chooses:
// AES-256-GCM, its key from PBKDF2-HMAC-SHA256 (kRounds rounds, random salt). Pure C++: the
// encryption is injected (mbedtls on the node, a stand-in in the tests).
//
// {"aethernode":"backup","format":1,"firmware":"0.3.0 InDev","name":"...","config":{...no secrets...},
//  "show":{...},"secrets":{"salt":"hex","iv":"hex","tag":"hex","data":"hex"}}
//
// What is secret is decided by the field's name, at any depth: every field whose name ends in Key,
// Pass or Token (T-04). The list of six names this used to keep missed the cluster key, the Sidus
// keys and each Aputure light's own key, which went into every backup readable. The encrypted part
// holds them at the same place in the same shape (the lights' keys in a "fixtures" list of the
// same length). A backup made before 0.22.2 holds them flat at the top, and reads the same way.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "config.h"
#include "playback.h"

namespace aether {
namespace backup {

constexpr unsigned kRounds = 10000;

struct Cipher {
  virtual ~Cipher() = default;
  virtual void random(uint8_t *out, size_t n) = 0;
  // Encrypts n bytes with the password's key; tag: the 16-byte GCM tag
  virtual bool seal(const std::string &password, const uint8_t salt[16], const uint8_t iv[12], const uint8_t *in,
                    size_t n, uint8_t *out, uint8_t tag[16]) = 0;
  // Decrypts; false if the password is wrong or the data was changed
  virtual bool open(const std::string &password, const uint8_t salt[16], const uint8_t iv[12], const uint8_t *in,
                    size_t n, const uint8_t tag[16], uint8_t *out) = 0;
};

// A field that goes in the encrypted part
bool secretName(const char *field);

// Builds a backup. "" if it couldn't be made whole (no memory just now, or the encryption failed).
std::string make(const NodeConfig &cfg, const Show &show, const std::string &password, Cipher &cipher);

// Reads a backup into cfg and show (both replaced only if everything checks out). err says why not:
// a wrong password, a file that isn't a backup, or settings that don't validate.
bool read(const std::string &json, const std::string &password, NodeConfig &cfg, Show &show, std::string &err,
          Cipher &cipher);

}  // namespace backup
}  // namespace aether
