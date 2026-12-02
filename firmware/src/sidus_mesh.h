// Aputure lights over Sidus Mesh, ESP32 side: the Bluetooth Mesh encryption behind the Sidus
// driver (aether/sidus.h), and the jobs that need the radio to themselves: pairing a light
// (provisioning over PB-ADV, then its app key and model binds) and resetting one.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "aether/sidus.h"

namespace aether {

class Advertiser;
class SidusEncoder;
struct NodeConfig;

namespace sidus_mesh {

// Call once in setup(), after Bluetooth is up.
void begin(Advertiser &adv);
// The node's Sidus keys and address, from the settings. Call on every config change.
void setKeys(const NodeConfig &cfg);
// Encrypts light commands for the Sidus driver
SidusEncoder &encoder();
// Call every loop(). Returns false while a job has the radio (don't tick the light drivers).
bool loop();

// Pairs the next Aputure light waiting to pair as `addr`. False if a job is already running.
bool startPairing(uint16_t addr);
// "idle", "scanning", "pairing", "configuring", "done" or "failed", and what happened
void pairStatus(std::string &state, std::string &msg);
struct Paired {
  uint16_t addr = 0;
  uint8_t elements = 1;
  uint8_t devKey[16] = {0};
  std::string uuid;  // hex
};
// A light that finished pairing, once (for the settings)
bool takePaired(Paired &out);
// Sends a light Config Node Reset so it can be paired again (by the node or the Sidus app). A job:
// false if the queue is full. A-137: the settings keep the light until resetState says Done.
bool resetLight(uint16_t addr, const uint8_t devKey[16]);
enum class ResetState : uint8_t { None, Resetting, Done, NoAnswer };
ResetState resetState(uint16_t addr);
void forgetReset(uint16_t addr);

// A light paired by the 0.10.0 test build, with its network keys, to bring into the settings
bool legacyLight(Paired &out, uint8_t netKey[16], uint8_t appKey[16]);
void clearLegacy();

// Diagnostics: "sidus selftest" and "sidus scan [s]" (serial and /api/sidus)
bool command(const std::string &line);
// What they said (the last 2 KB): its length, and a piece of it from `from` (GET /api/sidus sends
// it piece by piece, with no copy of the whole)
size_t outputSize();
size_t outputPiece(size_t from, char *dst, size_t cap);

// The Sidus keys are loaded, so the lights' messages can be built
bool keysLoaded();
// The node must stop sending from its present address: its sequence numbers have run out, or the
// keys and address came from somewhere else (a backup onto a spare, a cluster it has just joined)
// and how far the lights have counted that address is unknown. main.cpp moves it to a fresh one.
bool addressSpent();
// This board now sends with cfg's keys from cfg.sidusAddr. fromOne: an address nothing has sent
// from, so the count starts again at 1; false: keys the node made itself, the count carries on.
void startAddress(const NodeConfig &cfg, bool fromOne);
uint32_t sequence();  // the next number, for the status page
// How many times in a row the count couldn't be stored (A-138: nothing goes out until it can)
uint32_t sequenceStoreFails();
// Bytes of the jobs task's stack never used so far; -1 while it hasn't started (it starts with the
// first pairing, battery read or reset: O-02)
int taskStackFree();
// The addresses this board has sent from with the keys it has now, added to `out` (see SidusSent)
void sentFrom(std::vector<uint16_t> &out);

// Battery lights: asks one for its battery (a job: the radio is ours for up to about a second).
// False if a job is already running.
bool askBattery(uint16_t addr);
// Its last reading and how old it is; false if none yet, or none in kBatteryFreshMs (the reading is
// then let go: A-134, one 49.7 days old read as new)
constexpr uint32_t kBatteryFreshMs = 5 * 60000;
// The lights have something to send (main.cpp sets it every loop): a battery read waiting for its
// answer gives the radio back at once (A-78: a cue landing just after an ask waited up to a second
// on every light this node drives)
void setOutputWaiting(bool on);
// Asks in a row a light didn't answer (switched off, out of range): main.cpp asks it less often
uint8_t batteryMisses(uint16_t addr);
bool battery(uint16_t addr, sidus::Battery &out, uint32_t &ageMs);
bool busy();  // a job is running or waiting
// Called when a job gives the radio back, before the light drivers start again (A-81: a job's
// scan ended the bulbs' pairing-mode scan; main.cpp starts it again)
void onAirBack(void (*fn)());

}  // namespace sidus_mesh
}  // namespace aether
