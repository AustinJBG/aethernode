// The node's page over the USB cable. scripts/usb-page.py on a laptop serves the page at
// http://localhost:8080 and carries each of the browser's connections over the serial port as
// frame lines (aether/usb_frame.h); here they are opened to the node's own web server (port 80)
// and its live updates (port 81) at 127.0.0.1, so the page, its logins and its API are the same
// as over Wi-Fi. Nothing here waits: each loop pass moves what is ready.
#pragma once

#include <cstdint>
#include <string>

namespace usb_link {

// A frame line from the laptop: its text after the mark, without the line end
void lineIn(const std::string &text, uint32_t now);
// Moves bytes both ways; closes everything once the laptop has gone quiet. name: this node's
// name, sent in answer to the laptop's "still here"
void loop(uint32_t now, const char *name);

}  // namespace usb_link
