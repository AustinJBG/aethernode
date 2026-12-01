// Backup and restore (SPEC "System"): the file and what goes in it are aether/backup_file.h; this
// is the node's side, with the encryption from mbedtls.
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
