// Where the main loop is, for the report when it gets stuck (A-43). Pure C++.
//
// The loop watchdog crashes the node on purpose after 20 s without a loop, but the crash dump
// describes the task that aborted (the watchdog's own): both stuck reports on record said "In
// loopwatch at ...", nothing about the code that stalled. The loop now notes each part it enters
// (and the web server the request it is answering) in memory a restart keeps, and the report
// names it.
#pragma once

#include <cstddef>
#include <cstdint>

namespace aether {
namespace loop_stage {

// ---- the loop watchdog's arithmetic (T-15) ----
// How long the loop has been quiet: now - its last beat, signed. The watchdog reads the beat
// before millis(); a beat made after that read (the loop ran meanwhile) gives a small negative
// number, never 4294967 s (the false "stuck" that restarted 6e7c after 109 minutes).
inline int32_t quietMs(uint32_t now, uint32_t beat) { return static_cast<int32_t>(now - beat); }
inline bool stuck(uint32_t now, uint32_t beat, uint32_t limitMs) {
  return quietMs(now, beat) >= static_cast<int32_t>(limitMs);
}
// The out-of-memory part of a crash report: an allocation failed within 5 s of the crash (upS and
// failUpS are seconds since the boot; a failure "after" the crash, which can't be, doesn't count)
inline bool failedJustBefore(uint32_t upS, uint32_t failUpS) {
  return failUpS <= upS && upS - failUpS <= 5;
}
// "90 s", "15 min", "3 h 7 min"; into out (cap bytes, at least 16)
void duration(char *out, size_t cap, uint32_t seconds);

enum Stage : uint8_t {
  None = 0,
  Console,   // the USB console
  Network,   // Wi-Fi, Ethernet, the Wi-Fi trial
  Clock,     // NTP, the restart snapshot
  Peers,     // the node list
  Cluster,   // the cluster link
  Inputs,    // sACN, Art-Net, OSC
  Playback,  // looks, cues, effects, the merge and the light drivers
  Aputure,   // the Sidus mesh, battery reads
  Web,       // the web server and the live page
  Store,     // saving the settings and the show
  Other,
  Count
};

// "the web server", "the cluster link"... ("" for None)
const char *name(uint8_t stage);
// The report's line: "It was in the web server (POST /api/show)". route may be empty or null.
// Writes at most cap bytes, always ended.
void describe(char *out, size_t cap, uint8_t stage, const char *route);

}  // namespace loop_stage
}  // namespace aether
