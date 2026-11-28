// Aputure Sidus Mesh, test build: provisions an Aputure light (a Bluetooth SIG Mesh node on Telink
// firmware) into AetherNode's own mesh over the advertising bearer (PB-ADV), configures it, and
// sends it the Sidus light commands (vendor opcode 0x26). Driven from the serial console or
// POST /api/sidus?cmd=...; GET /api/sidus returns the recent output.
#pragma once

#include <string>

namespace aether {

class Advertiser;

namespace sidus {

// Call once in setup(), after Bluetooth is up.
void begin(Advertiser &adv);
// Call every loop(). Returns false while a test needs the radio (skip the BR Mesh driver's tick).
bool loop();
// "sidus ..." command lines. Returns false if the line isn't one.
bool command(const std::string &line);
// Recent output
std::string output();

}  // namespace sidus
}  // namespace aether
