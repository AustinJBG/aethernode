// Backup and restore (SPEC "System"): one JSON file with the node's settings, lights, scenes and
// cues, so a spare node can take over. The secrets (mesh key, Wi-Fi, access-point and admin
// passwords, API token) go in encrypted with a password the user chooses: AES-256-GCM, key from
// PBKDF2-HMAC-SHA256 (10 000 rounds, random salt).
//
// {"aethernode":"backup","format":1,"firmware":"0.3.0 InDev","name":"...","config":{...no secrets...},
//  "show":{...},"secrets":{"salt":"hex","iv":"hex","tag":"hex","data":"hex"}}
#pragma once

#include <string>

#include "aether/config.h"
#include "aether/playback.h"

namespace aether {

// Builds a backup. Returns "" if the encryption failed.
std::string makeBackup(const NodeConfig &cfg, const Show &show, const std::string &password);

// Reads a backup into cfg and show (both replaced only if everything checks out). err says why not:
// a wrong password, a file that isn't a backup, or settings that don't validate.
bool readBackup(const std::string &json, const std::string &password, NodeConfig &cfg, Show &show, std::string &err);

}  // namespace aether
