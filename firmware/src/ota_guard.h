// Firmware update safety net (SPEC: "a failed update rolls back"). After an update the node boots
// the new firmware on trial. Each boot on trial is counted; once it has run for a minute and is
// on the network (or has its access point open) the trial ends. If it restarts three times
// without getting there (a crash loop, a watchdog reset, five minutes off the network), the next
// boot switches back to the previous firmware. The rules: aether/ota_trial.h.
#pragma once

#include <cstdint>

namespace aether {

namespace ota_guard {

// Call first thing in setup(). Rolls back (and restarts) if the trial has failed.
void onBoot();
// Call every loop with whether the node is reachable: ends the trial, or after giveUpMs
// unreachable (ota_trial::giveUpAfter) counts this boot as failed and restarts.
void loop(uint32_t nowMs, bool reachable, uint32_t giveUpMs);
// Call before the new firmware becomes the boot image (before Update.end()): the trial is then
// in place whatever happens next. clearTrial() if the image is refused after all.
void startTrial();
void clearTrial();
// True if this boot is a trial of new firmware; rolledBack() if the last update was undone.
bool onTrial();
bool rolledBack();

}  // namespace ota_guard

}  // namespace aether
