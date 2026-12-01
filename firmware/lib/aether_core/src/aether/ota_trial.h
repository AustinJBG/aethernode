// The rules of a firmware update's trial (ota_guard.cpp keeps the state in NVS and acts on them).
// Pure C++.
//
// After an update the node boots the new firmware on trial. The trial names the flash slot the
// new firmware was written to, so a trial set for firmware that never became the boot image (the
// power went in between) is dropped rather than held against the firmware that did boot.
//
// The new firmware is kept once it has run for a minute AND the node is reachable: an address on
// Ethernet or Wi-Fi, or its own access point open. Uptime alone used to be enough, so firmware
// that never got on the network was kept. Proof by a request or the leader isn't asked for: an
// unattended node, or a venue whose network is down, would roll good firmware back.
//
// Five minutes without being reachable (longer if the access point opens later) counts as a
// failed boot (the node restarts), and so does a crash. The fourth boot on trial goes back to the
// previous firmware.
#pragma once

#include <cstdint>
#include <string>

namespace aether {
namespace ota_trial {

constexpr uint8_t kMaxBoots = 3;
constexpr uint32_t kHealthyMs = 60000;
constexpr uint32_t kGiveUpMs = 5 * 60000;

struct Stored {
  bool trial = false;
  uint8_t boots = 0;   // boots on trial so far
  std::string slot;    // the slot the trial is for ("" = set by older firmware: any)
  bool rolled = false; // the last update was undone
};

enum class Boot {
  Normal,    // no trial
  OnTrial,   // counted (boots is one more): run it
  Stale,     // the trial is for another slot: drop it
  RollBack,  // too many boots: go back to the other slot
};

// What this boot is. `s` is updated with what to store before going on (boots counted, a stale
// trial cleared).
inline Boot onBoot(Stored &s, const std::string &runningSlot) {
  if (!s.trial) return Boot::Normal;
  if (!s.slot.empty() && s.slot != runningSlot) {
    s.trial = false, s.boots = 0, s.slot.clear();
    return Boot::Stale;
  }
  if (s.boots + 1 > kMaxBoots) return Boot::RollBack;
  s.boots++;
  return Boot::OnTrial;
}

// After the attempt to switch to the other slot. Only a switch that worked ends the trial and
// marks the update undone; one that failed leaves everything as it was (and this boot runs on,
// off trial, so it doesn't restart again and again).
inline void afterRollBack(Stored &s, bool switched) {
  if (!switched) return;
  s.trial = false, s.boots = 0, s.slot.clear(), s.rolled = true;
}

enum class Verdict { Wait, Keep, Fail };

// How long to wait for the network: five minutes, or longer when the node's access point only
// opens later than that (its fallback can be set up to 600 s), so a Wi-Fi outage never fails it
inline uint32_t giveUpAfter(uint32_t apFallbackS) {
  const uint32_t ap = apFallbackS * 1000 + 2 * 60000;
  return ap > kGiveUpMs ? ap : kGiveUpMs;
}

// Called while on trial with the time since boot and whether the node is reachable now
inline Verdict check(uint32_t upMs, bool reachable, uint32_t giveUpMs = kGiveUpMs) {
  if (upMs >= kHealthyMs && reachable) return Verdict::Keep;
  if (upMs >= giveUpMs) return Verdict::Fail;
  return Verdict::Wait;
}

}  // namespace ota_trial
}  // namespace aether
