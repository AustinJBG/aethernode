// Pairing bulbs to our own mesh key, with no BR Mesh app. Pure C++.
//
// An unpaired bulb advertises an identity packet (F0 FF ... 5E 36 7B C4) during its pairing window
// after power-up. While scanning we list every one we hear, with signal strength and when it was
// first and last heard; a bulb not heard for `goneMs` is reported GONE with how long it was
// advertising, which measures the pairing window. Pairing sends the provision command (type 2)
// repeatedly for `pairDurationMs`, then reports whether the bulb is still advertising its
// identity (it would stop if it accepted the key, if it behaves like the app's bulbs).
// Protocol facts from KDragon75/fastcon's notes; our own implementation.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "brmesh_driver.h"
#include "hal.h"

namespace aether {

struct PairingTunables {
  uint32_t wakeIntervalMs = 1000;  // send a scan/wake broadcast this often while scanning (0 = never)
  uint32_t pairDurationMs = 15000; // how long to keep sending a bulb's provision command
  uint32_t pairIntervalMs = 250;   // how often to resend it
  uint32_t goneMs = 5000;          // not heard for this long = stopped advertising
  uint8_t group = 1;               // group byte written at pairing
};

struct SeenBulb {
  uint8_t deviceId[6];
  uint8_t info[6];  // the advert's undecoded bytes (0-3 and 10-11): maybe model / LED type
  uint8_t addr[6];
  int8_t rssi;
  uint32_t firstMs, lastMs, count;
  bool gone;
  // pairing
  uint8_t lightId;      // 0 = not assigned
  bool pairing;         // provision command being sent
  bool pairSent;        // a pairing run finished
  // A-105: it was still advertising as unpaired at the end of its run, so it may not have taken
  // the key. It's added anyway (whether a bulb that took it stops is still to be seen on real
  // bulbs), and the page says to check it with Flash.
  bool unsure;
  uint32_t pairStartMs, pairUntilMs, nextSendMs, provisionsSent;
  uint32_t lastHeardWhilePairingMs;
};

class Pairing {
 public:
  Pairing(BrMeshDriver &drv, Scanner &scanner, const Clock &clock, LogSink &log)
      : drv_(drv), scanner_(scanner), clock_(clock), log_(log) {}

  bool startScan();
  void stopScan();
  bool scanning() const { return scanner_.scanning(); }
  const Scanner &scanner() const { return scanner_; }

  // Logs every FastCon advertisement heard (deduplicated), for protocol research.
  void setSniff(bool on) { sniff_ = on; }
  bool sniff() const { return sniff_; }

  // Pair one listed bulb (index from list()) as lightId. Needs a mesh key on the driver.
  bool pair(size_t index, uint8_t lightId);
  // Pair every listed bulb not yet paired, giving each the next free light ID. Returns how many.
  size_t pairAll();
  // Pair every new bulb the moment it's heard, and a bulb heard again after its run (A-106: power-
  // cycled closer to the node after a first try that failed, it used to be ignored until a restart)
  void setAutoPair(bool on) { autoPair_ = on; }
  bool autoPair() const { return autoPair_; }

  // Light IDs already in use, so new bulbs get the next free one
  void setUsedIds(const std::vector<uint8_t> &ids);
  uint8_t nextFreeId() const;

  void printList();
  void clear();
  void tick();

  const std::vector<SeenBulb> &bulbs() const { return bulbs_; }
  PairingTunables &tunables() { return tun_; }
  // Lights paired in this session (light IDs), for adding to the 'all' list
  const std::vector<uint8_t> &pairedIds() const { return paired_; }
  // The undecoded advert bytes of the bulb paired as this light, as hex; "" if not seen
  std::string bulbCode(uint8_t lightId) const;

 private:
  void onResult(const ScanResult &r, uint32_t now);
  void beginPair(SeenBulb &b, uint8_t lightId, uint32_t now);
  void logDevice(const char *tag, const SeenBulb &b, uint32_t now);
  bool idUsed(uint8_t id) const;

  BrMeshDriver &drv_;
  Scanner &scanner_;
  const Clock &clock_;
  LogSink &log_;
  PairingTunables tun_;

  std::vector<SeenBulb> bulbs_;
  std::vector<uint8_t> used_;
  std::vector<uint8_t> paired_;
  bool autoPair_ = false;
  bool sniff_ = false;
  uint32_t nextWakeMs_ = 0;
  uint32_t scanStartMs_ = 0;
  uint8_t lastSniff_[31] = {0};
  uint8_t lastSniffLen_ = 0;
};

}  // namespace aether
