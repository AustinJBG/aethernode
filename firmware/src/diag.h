// Why the node last restarted, and what went wrong if it crashed.
//
// At boot it reads the reset reason and, after a crash, the crash dump the chip saved to flash
// (the task, where it stopped and the call chain). A failed memory allocation is noted in memory
// that survives the restart, so a crash from running out of memory says so, with the sizes. The
// last crash's report is kept in the settings store until the next one replaces it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace diag {

// First thing in setup()
void begin();
// Every loop: keeps the uptime for the next report and warns once when memory runs low
void loop(uint32_t nowMs);
// The main loop is alive (loop() does it; long jobs inside one pass call it too). If it isn't
// heard for kStuckMs, a watchdog makes the node crash on purpose: the chip saves a crash dump with
// every task's call stack (where the loop was stuck), and the node restarts instead of hanging.
void beat();
// Where the loop is now (aether/loop_stage.h) and, in the web server, the request it is answering:
// kept over the restart, so a stuck report names them (A-43). No allocating: a store each.
void stage(uint8_t s);
void route(const char *method, const char *uri);
// Called about once a second from the task that watches the main loop, so it runs while the loop
// is stuck. It must not allocate, log or wait. (web.cpp cuts off a firmware upload that has gone
// silent from here: the loop is inside the upload, waiting for bytes that will not come.)
void everySecond(void (*fn)());
constexpr uint32_t kStuckMs = 20000;

// On the Wi-Fi or the cable but nothing could be sent for this long (seen once: every send failed for lack of
// memory, the page and the cluster went quiet and only a restart fixed it): the node restarts
// itself, and the report says so with the memory then. It never returns.
constexpr uint32_t kNetStuckS = 60;
[[noreturn]] void netStuck(uint32_t seconds);
// The reset reason other nodes see: esp_reset_reason(), or this after netStuck()
constexpr int kNetStuckReason = 32;
// The Bluetooth controller stopped taking commands (A-108): every advertisement was refused for
// kRadioStuckMs, so no light could be sent to. The node restarts, and the report says so.
constexpr uint32_t kRadioStuckMs = 10000;
[[noreturn]] void radioStuck(uint32_t seconds, uint32_t lastError);
constexpr int kRadioStuckReason = 33;
int resetCode();
// Seconds since the start, from the 64-bit timer (A-134: millis() / 1000 started again from 0 at
// 49.7 days, in the Nodes list and in a crash report's "after N min")
uint32_t uptimeS();

// This boot's cause, short: "power on", "crash", "stuck (watchdog)", "power dip", "restart", ...
const char *restart();
// The same for any node's reset reason (esp_reset_reason), e.g. from its cluster Hello
const char *reasonText(int resetReason);
bool reasonIsCrash(int resetReason);
// The restart came from a crash or a watchdog
bool crashed();
// The last crash's report (kept across restarts), "" if there's none
const std::string &lastCrash();
uint32_t crashCount();
// Allocations that failed since boot (some are handled, a crash from one isn't)
uint32_t allocFails();
// The biggest block that can be allocated now
size_t largestBlock();
// Stack never used so far, in bytes: the main loop's (read once a second), the loop watchdog's
// (-1 before it starts). T-23
uint32_t loopStackFree();
int watchStackFree();
// Memory is low: less than this is free, or the biggest block is small
constexpr size_t kLowFree = 20 * 1024, kLowBlock = 8 * 1024;
bool memoryLow();

}  // namespace diag
