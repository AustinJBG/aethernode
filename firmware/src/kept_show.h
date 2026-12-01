// The show a stand-alone node had, kept over a crash, a watchdog or a software restart (A-77,
// aether/restart_keep.h): the bytes live in memory that a restart leaves alone and a power cut
// doesn't. In a cluster the next leader carries on instead (cluster_link).
#pragma once

#include <cstdint>

#include "aether/config.h"
#include "aether/node_core.h"
#include "aether/playback.h"

namespace kept_show {

// In setup(), before the power-up scene: puts back the show from before the restart if there is
// one for this firmware and the restart wasn't a power cut. The grand master and blackout come
// back in master and blackout, for the caller to set. Returns how many lights it holds, at least 1
// when anything came back (0: nothing did).
size_t restore(aether::Playback &pb, aether::NodeCore &node, const aether::NodeConfig &cfg, uint8_t &master,
               bool &blackout);
// Every loop: what's showing, once a second
void loop(uint32_t now, const aether::Playback &pb, aether::NodeCore &node, const aether::NodeConfig &cfg);
// A factory reset, a restored backup: nothing kept, and nothing more until the restart
void forget();

}  // namespace kept_show
