// The cluster link on the ESP32 (see aether/cluster.h): ESP-NOW broadcasts on the Wi-Fi channel,
// sealed with AES-CCM and the cluster key; the frame counter and the shared data's version kept
// in NVS; and the glue that keeps this node's shared settings and show the same as the other
// members'. The shared data is "<length of the settings JSON>\n<settings JSON><show JSON>".
#pragma once

#include <functional>
#include <string>

#include "aether/cluster.h"
#include "aether/config.h"
#include "aether/hal.h"
#include "aether/playback.h"

namespace aether {
namespace cluster_link {

struct Hooks {
  NodeConfig *cfg;
  Show *show;
  const Clock *clock;
  LogSink *log;
  // Another member's settings and show were applied over ours: rebuild, save. `inputs` = the
  // network inputs changed (universe, sACN, Art-Net, OSC), so the listeners must restart.
  std::function<void(bool inputs)> applied;
  // Our Sidus address moved (another member had it): rebuild, save
  std::function<void()> sidusMoved;
};

void begin(const Hooks &h);
// After a cluster field, the name or the priority changed (create, join, leave, a settings edit)
void reconfigure();
// Made a new cluster here: our settings and show become its first version
void created();
// Joined a cluster: take the others' settings and show (ours are replaced on the first sync)
void joined();
void loop();

const cluster::Core &core();
// The channel the Wi-Fi is on now (a new cluster uses it)
uint8_t wifiChannel();
// This node's ID on the link (its Wi-Fi MAC)
uint64_t selfId();

}  // namespace cluster_link
}  // namespace aether
