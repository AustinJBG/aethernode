// The board this build is for: the PlatformIO env's name, which the update feed and the image's
// board marker (aether/board_marker.h) use too
#pragma once

#ifdef AETHER_ETH
#define AETHER_BOARD_NAME "wt32-eth01"
#else
#define AETHER_BOARD_NAME "esp32dev"
#endif
