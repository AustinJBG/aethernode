// Phase 1 serial console: one command per line. Pure C++ (the board feeds it lines from USB).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "brmesh_driver.h"
#include "hal.h"
#include "throughput_test.h"

namespace aether {

// Parses "8 hex characters" into 4 key bytes, first pair first (same as esphome-fastcon's mesh_key).
bool parseMeshKey(const std::string &hex, uint8_t out[4]);
// Parses a light target: "3", "1,2,5" or "all" (uses allIds). IDs must be 1-255.
bool parseTargets(const std::string &arg, const std::vector<uint8_t> &allIds, std::vector<uint8_t> &out);
// Splits a line on spaces/tabs.
std::vector<std::string> splitWords(const std::string &line);

class Console {
 public:
  Console(BrMeshDriver &drv, ThroughputTest &test, LogSink &log, Advertiser &adv)
      : drv_(drv), test_(test), log_(log), adv_(adv) {}

  void setLightIds(const std::vector<uint8_t> &ids) { lights_ = ids; }
  const std::vector<uint8_t> &lightIds() const { return lights_; }

  void handleLine(const std::string &line);
  void printHelp();
  void printStatus();
  void printTunables();

 private:
  bool needTargets(const std::vector<std::string> &w, size_t idx, std::vector<uint8_t> &ids);
  void sendAll(const std::vector<uint8_t> &ids, const LightCommand &cmd);
  void cmdTune(const std::vector<std::string> &w);

  BrMeshDriver &drv_;
  ThroughputTest &test_;
  LogSink &log_;
  Advertiser &adv_;
  std::vector<uint8_t> lights_;
};

}  // namespace aether
