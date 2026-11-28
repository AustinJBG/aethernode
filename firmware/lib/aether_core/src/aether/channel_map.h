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
// - otherwise -> RGB colour at brightness = dimmer
// White comes from one of two places, set per light:
// - Rgb (default): from the red, green and blue LEDs. White only = R=G=B=W; with a colour, W pales
//   it toward white (pastels). Works on every bulb. (The first bulb tested, an RGB BR Mesh bulb,
//   ignores every white-LED command.)
// - Leds: the bulb's own white LEDs. White only = white mode at dimmer x W; with a colour, W is
//   sent in the same command on both white LEDs.
enum class WhiteSource : uint8_t { Rgb, Leds };
LightCommand mapBrMesh5ch(const FixtureValues &v, WhiteSource white = WhiteSource::Leds);

// 0..255 -> 1..127 (callers handle 0 = off)
uint8_t dmxToFastconBrightness(uint8_t level);

}  // namespace aether
