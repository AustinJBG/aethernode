#include "loop_stage.h"

#include <cstdio>

namespace aether {
namespace loop_stage {

const char *name(uint8_t s) {
  switch (s) {
    case Console: return "the USB console";
    case Network: return "the network (Wi-Fi, Ethernet)";
    case Clock: return "the clock";
    case Peers: return "the node list";
    case Cluster: return "the cluster link";
    case Inputs: return "reading sACN, Art-Net or OSC";
    case Playback: return "the looks, cues and light output";
    case Aputure: return "the Aputure radio";
    case Web: return "the web server";
    case Store: return "saving the settings or the show";
    case Other: return "the rest of the loop";
    default: return "";
  }
}

void describe(char *out, size_t cap, uint8_t stage, const char *route) {
  if (!out || !cap) return;
  const char *n = name(stage);
  if (!*n) {
    snprintf(out, cap, "Where in the loop isn't known");
    return;
  }
  if (route && *route)
    snprintf(out, cap, "It was in %s (%s)", n, route);
  else
    snprintf(out, cap, "It was in %s", n);
}

void duration(char *out, size_t cap, uint32_t s) {
  if (s < 120) snprintf(out, cap, "%u s", static_cast<unsigned>(s));
  else if (s < 7200) snprintf(out, cap, "%u min", static_cast<unsigned>(s / 60));
  else snprintf(out, cap, "%u h %u min", static_cast<unsigned>(s / 3600), static_cast<unsigned>(s % 3600 / 60));
}

}  // namespace loop_stage
}  // namespace aether
