// OSC input (UDP, default port 8000): parsing and mapping addresses to node actions. Pure C++.
//
// Addresses (an "/aether" prefix is optional):
//   /cue/go            next cue         /cue/go <n>  or  /cue/<n>/go   go to cue n
//   /cue/back          previous cue     (these are cue list 1)
//   /list/<l>/go [n], /list/<l>/back, /list/<l>/cue/<n>/go          the same on cue list l
//   /look/<n>/go [fade s]               recall look n (/scene/<n>/go works too)
//   /master <level>    grand master     /group/<n>/master <level>   group submaster
//   /blackout <0|1>    /release         clear local levels and effects
//   /effect/stop       stop every effect
//   /light/<target>/dim|red|green|blue|white <level> [fade s]
//   /light/<target>/rgb <r> <g> <b> [fade s]
// <target> is a light ID, a group (g2), a list (1,4,g2) or "all". A level is a float 0-1 or an
// int 0-255. Messages in a bundle are run in order (time tags are ignored).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace aether {

struct OscArg {
  char type = 0;  // 'i', 'f', 's', 'T', 'F'
  int32_t i = 0;
  float f = 0;
  std::string s;
};

struct OscMsg {
  std::string address;
  std::vector<OscArg> args;
};

// A packet (a message or a bundle, nested bundles too) into its messages. False if malformed.
bool parseOscPacket(const uint8_t *buf, size_t len, std::vector<OscMsg> &out);

struct OscAction {
  enum class Kind { CueGo, CueGoTo, CueBack, LookGo, Master, GroupMaster, Blackout, Release, EffectStop, Light, LookRelease, ListRelease };
  Kind kind = Kind::CueGo;
  int n = 0;              // cue number (1-based), look id or group id
  uint8_t list = 1;       // cue list (1-8)
  uint8_t level = 0;      // master, group master, blackout (0/1)
  std::string target;     // Light: "1,g2", "all", ...
  // Light: which channels to set (dim, r, g, b, w) and their values
  bool has[5] = {false, false, false, false, false};
  uint8_t v[5] = {0, 0, 0, 0, 0};
  int32_t fadeMs = -1;    // -1 = default (snap for lights, the look's own for looks)
};

// Maps a message to an action. False (with err) if the address or its arguments aren't known.
bool oscToAction(const OscMsg &m, OscAction &a, std::string &err);

}  // namespace aether
