// BR Mesh 5-channel profile (Dim, R, G, B, W) -> FastCon light command. Pure C++.
//
// Phase 1 version: linear, no gamma or dimmer curves yet (those come with the node core).
#pragma once

#include "light_command.h"
#include "output_driver.h"

namespace aether {

// DMX-style: the dimmer is the master and each colour channel sets that emitter's level.
// - dimmer 0, or every colour and white at 0 -> off
// - white only (R=G=B=0, W>0) -> white mode, brightness = dimmer x white
// - otherwise -> RGB colour at brightness = dimmer, with W sent in the same command on both white
//   LEDs (warm and cold). Whether the bulb mixes white with colour or drops one is what the LED
//   test on the Lights tab finds out.
LightCommand mapBrMesh5ch(const FixtureValues &v);

// 0..255 -> 1..127 (callers handle 0 = off)
uint8_t dmxToFastconBrightness(uint8_t level);

}  // namespace aether
