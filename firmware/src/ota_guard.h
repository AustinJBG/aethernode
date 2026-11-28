// Firmware update safety net (SPEC: "a failed update rolls back"). After an update the node boots
// the new firmware on trial. Each boot on trial is counted; once it has run healthily for a minute
// the trial ends. If it restarts three times without getting there (a crash loop, a watchdog
// reset), the next boot switches back to the previous firmware.
#pragma once

#include <cstdint>

namespace aether {

namespace ota_guard {

// Call first thing in setup(). Rolls back (and restarts) if the trial has failed.
void onBoot();
// Call every loop: ends the trial once the node has been up for `healthyMs`.
void loop(uint32_t nowMs, uint32_t healthyMs = 60000);
// Call after a new firmware has been written, before the restart.
void startTrial();
// True if this boot is a trial of new firmware; rolledBack() if the last update was undone.
bool onTrial();
bool rolledBack();

}  // namespace ota_guard

}  // namespace aether
