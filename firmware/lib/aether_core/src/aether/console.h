// Phase 1 serial console: one command per line. Pure C++ (the board feeds it lines from USB).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "brmesh_driver.h"
#include "hal.h"
#include "pairing.h"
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
  using RandomFn = uint32_t (*)();

  Console(BrMeshDriver &drv, ThroughputTest &test, Pairing &pairing, LogSink &log, Advertiser &adv, RandomFn rnd)
      : drv_(drv), test_(test), pairing_(pairing), log_(log), adv_(adv), rnd_(rnd) {}

  void setLightIds(const std::vector<uint8_t> &ids) {
    lights_ = ids;
    pairing_.setUsedIds(ids);
  }
  // Adds lights paired this session to the 'all' list (call every loop)
  void syncPairedLights();
  const std::vector<uint8_t> &lightIds() const { return lights_; }

  void handleLine(const std::string &line);
  void printHelp();
  void printStatus();
  void printTunables();

 private:
  bool needTargets(const std::vector<std::string> &w, size_t idx, std::vector<uint8_t> &ids);
  void sendAll(const std::vector<uint8_t> &ids, const LightCommand &cmd);
  void cmdTune(const std::vector<std::string> &w);
  void cmdPair(const std::vector<std::string> &w);
  void cmdSeq(const std::vector<std::string> &w);
  void cmdGroup(const std::vector<std::string> &w);
  void sendGroup(const LightCommand &cmd);
  void printGroup();

  // The group experiment's layout ('gx'): kind nibble, address (-1 = the pairing group), subtype
  uint8_t gxKind_ = 4;
  int16_t gxAddr_ = -1;
  uint8_t gxSub_ = 0;
  uint8_t gxAddr() const;

  BrMeshDriver &drv_;
  ThroughputTest &test_;
  Pairing &pairing_;
  LogSink &log_;
  Advertiser &adv_;
  RandomFn rnd_;
  std::vector<uint8_t> lights_;
  size_t pairedSynced_ = 0;
};

}  // namespace aether
