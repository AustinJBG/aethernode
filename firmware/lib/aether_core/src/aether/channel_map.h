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
// The bulbs are in colour mode or white mode, never both: a command carrying colour and white-LED
// levels together is dropped (tested on C-2, protocol-notes 2026-11-28). So W is never sent in a
// colour command. Where white comes from, per light:
// - Auto (default): white alone uses the bulb's white LEDs (a clean neutral white, dimmer x W);
//   with a colour, W is added to R, G and B through the RGB LEDs and the result scaled down so
//   nothing clips: R=255 W=255 is pink (255,128,128), and colour and white each move the mix.
// - Rgb: always the RGB LEDs, white alone too (R=G=B=W). For a bulb without white LEDs.
// RGB white: the red, green and blue levels that make this bulb's white from its RGB LEDs, at
// W=255. Set to match the white LEDs' tint and brightness, Auto doesn't jump when a colour joins
// white (the bulb switches LED sets there). Default 255,255,255.
enum class WhiteSource : uint8_t { Auto, Rgb };
struct RgbWhite {
  uint8_t r = 255, g = 255, b = 255;
};
LightCommand mapBrMesh5ch(const FixtureValues &v, WhiteSource white = WhiteSource::Auto, RgbWhite tint = {});

// 0..255 -> 1..127 (callers handle 0 = off)
uint8_t dmxToFastconBrightness(uint8_t level);

}  // namespace aether
