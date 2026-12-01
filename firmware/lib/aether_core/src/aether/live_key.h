// When the live status is worth sending again. Pure C++ (ArduinoJson).
//
// The page's live connection was sent the whole status four times a second whether anything had
// changed or not: the check compared it with the last one sent, but the status carries counters,
// memory and timers that move every time, so it never matched (O-08). About 10 KB a second per
// open page, sharing the radio with ESP-NOW and Bluetooth, and a 2.5 KB copy kept to compare with.
// Now the status is keyed by everything except those: a change on stage goes out within 250 ms,
// and the counters at most once a second.
#pragma once

#include <ArduinoJson.h>

#include <cstdint>

namespace aether {
namespace live_key {

// A field (at any depth) whose value moves without anything on stage changing: packet and frame
// counters, memory, signal, uptime and ages
bool diagnostic(const char *name);
// A hash of the document without those fields
uint32_t of(JsonVariantConst v);

}  // namespace live_key
}  // namespace aether
