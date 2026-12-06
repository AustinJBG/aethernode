#include "usb_link.h"

#include <Arduino.h>
#include <cstdlib>
#include <WiFi.h>
#include <lwip/sockets.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <deque>

#include "aether/usb_frame.h"

namespace usb_link {
namespace {

using namespace aether;

// Two at a time: the laptop sends the page's requests one after another (the web server answers
// one at a time anyway) and keeps one live-updates socket. Each takes two of the node's 16
// sockets (this end and the server's).
constexpr int kChannels = 2;
// The laptop says "still here" every 2 s; with nothing for this long it has gone (closed, cable
// out), and what it had open is closed here
constexpr uint32_t kQuietMs = 10000;
// A connection with nothing either way for this long is closed (the laptop's close was lost on
// the way, say). Live updates send at least every 2 s.
constexpr uint32_t kIdleMs = 30000;

struct Channel {
  bool on = false;
  uint8_t id = 0;
  WiFiClient c;
  std::string toNode;  // from the laptop, not yet taken by the socket
  size_t ackDue = 0;   // bytes taken by the socket, not yet acknowledged to the laptop
  bool closing = false;  // the node's end closed: 'c' still to be sent (after its data)
  uint32_t at = 0;       // when something last went either way
};

Channel g_ch[kChannels];
uint32_t g_heardAt = 0;
bool g_heard = false;
bool g_pongDue = false;
// The serial speed: 115200 as the node starts (what a terminal expects). The laptop asks for more
// once it hears the node, and it goes back to 115200 once the laptop has gone quiet.
constexpr uint32_t kBaseBaud = 115200;
uint32_t g_baud = kBaseBaud;
uint32_t g_baudDue = 0;  // asked for, not yet answered
// Answers to opens, still to be sent: kind ('o' or 'f') and channel
std::string g_replies;

// Everything above belongs to the link's own task (below). The loop only hands it what came in:
// the web server writes a whole page before it returns, and waits while the page doesn't fit in
// its socket, so whatever carries the page to the cable has to run while the loop is held there.
SemaphoreHandle_t g_lock = nullptr;
std::deque<usb_frame::Frame> g_inbox;  // frames from the laptop, oldest first
bool g_spoiled = false;                // a spoiled frame came in
std::string g_name;                    // the node's name, for the laptop
TaskHandle_t g_task = nullptr;

Channel *find(uint8_t id) {
  for (Channel &ch : g_ch)
    if (ch.on && ch.id == id) return &ch;
  return nullptr;
}

// A whole frame onto the serial port, or nothing if it doesn't fit yet (a frame is never split:
// a log line written between its halves would spoil it)
bool out(const std::string &frame) {
  if (Serial.availableForWrite() < static_cast<int>(frame.size())) return false;
  Serial.write(reinterpret_cast<const uint8_t *>(frame.data()), frame.size());
  return true;
}

void drop(Channel &ch) {
  ch.c.stop();
  ch.c = WiFiClient();
  ch.on = false;
  ch.closing = false;
  ch.ackDue = 0;
  std::string().swap(ch.toNode);
}

void open(uint8_t id, const std::string &portText) {
  if (Channel *old = find(id)) drop(*old);  // (the laptop reused a number it had given up on)
  const uint16_t port = portText == "80" ? 80 : portText == "81" ? 81 : 0;
  Channel *slot = nullptr;
  for (Channel &ch : g_ch)
    if (!ch.on) {
      slot = &ch;
      break;
    }
  bool ok = false;
  if (port && slot) {
    slot->c = WiFiClient();
    // to this node's own servers: on 127.0.0.1 the connection is made at once
    ok = slot->c.connect(IPAddress(127, 0, 0, 1), port, 200) && slot->c.fd() >= 0;
    if (ok) {
      slot->on = true;
      slot->at = millis();
      slot->id = id;
      slot->closing = false;
      slot->ackDue = 0;
      slot->toNode.clear();
    } else {
      slot->c.stop();
    }
  }
  g_replies += ok ? 'o' : 'f';
  g_replies += static_cast<char>(id);
}

// Bytes from the laptop into the socket, as far as it takes them now
void push(Channel &ch) {
  if (ch.toNode.empty() || ch.closing) return;
  const int n = lwip_send(ch.c.fd(), ch.toNode.data(), ch.toNode.size(), MSG_DONTWAIT);
  if (n > 0) {
    ch.toNode.erase(0, static_cast<size_t>(n));
    ch.ackDue += static_cast<size_t>(n);
    ch.at = millis();
  } else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
    ch.closing = true;
  }
}

// Bytes from the socket to the laptop, a frame at a time while they fit on the serial port
void pull(Channel &ch) {
  for (int k = 0; k < 4 && !ch.closing; k++) {
    // what a full data frame takes on the wire: its base64, the head, the CRC and line breaks
    const int room = Serial.availableForWrite();
    if (room < 64) return;
    size_t want = static_cast<size_t>(room - 20) / 4 * 3;
    if (want > usb_frame::kMaxData) want = usb_frame::kMaxData;
    uint8_t buf[usb_frame::kMaxData];
    const int n = lwip_recv(ch.c.fd(), buf, want, MSG_DONTWAIT);
    if (n > 0) {
      out(usb_frame::make('d', ch.id, buf, static_cast<size_t>(n)));  // (it fits: see want)
      ch.at = millis();
    } else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
      ch.closing = true;  // the node's end closed (a page served), or the socket failed
    } else {
      return;  // nothing more yet
    }
  }
}

void handle(const usb_frame::Frame &f, uint32_t now) {
  g_heard = true;
  g_heardAt = now;
  switch (f.kind) {
    case 'P':
      // "new": the laptop's script has just started, so what an earlier run left open is closed
      if (f.data == "new")
        for (Channel &ch : g_ch)
          if (ch.on) drop(ch);
      g_pongDue = true;
      break;
    case 'O':
      open(f.channel, f.data);
      break;
    case 'D':
      if (Channel *ch = find(f.channel)) {
        ch->toNode += f.data;
        push(*ch);
      } else {
        g_replies += 'c';
        g_replies += static_cast<char>(f.channel);
      }
      break;
    case 'B': {
      const uint32_t want = static_cast<uint32_t>(strtoul(f.data.c_str(), nullptr, 10));
      if (want == 115200 || want == 230400 || want == 460800 || want == 921600) g_baudDue = want;
      break;
    }
    case 'C':
      if (Channel *ch = find(f.channel)) drop(*ch);
      break;
    default:
      break;
  }
}

void step(uint32_t now, const std::string &name) {
  if (!g_heard) return;  // no laptop since the node started: nothing to do
  if (now - g_heardAt > kQuietMs) {
    for (Channel &ch : g_ch)
      if (ch.on) drop(ch);
    g_replies.clear();
    g_pongDue = false;
    g_baudDue = 0;
    g_heard = false;
    if (g_baud != kBaseBaud) {
      Serial.flush();
      Serial.updateBaudRate(kBaseBaud);
      g_baud = kBaseBaud;
    }
    return;
  }
  while (g_replies.size() >= 2) {
    if (!out(usb_frame::make(g_replies[0], static_cast<uint8_t>(g_replies[1])))) break;
    g_replies.erase(0, 2);
  }
  // The answer goes at the old speed, all of it, before the switch
  if (g_baudDue && out(usb_frame::make('b', 0, std::to_string(g_baudDue)))) {
    Serial.flush();
    Serial.updateBaudRate(g_baudDue);
    g_baud = g_baudDue;
    g_baudDue = 0;
  }
  if (g_pongDue && out(usb_frame::make('p', 0, name))) g_pongDue = false;
  for (Channel &ch : g_ch) {
    if (!ch.on) continue;
    if (now - ch.at > kIdleMs && static_cast<int32_t>(now - ch.at) > 0) ch.closing = true;
    push(ch);
    if (ch.ackDue) {
      const std::string n = std::to_string(ch.ackDue);
      if (out(usb_frame::make('a', ch.id, n))) ch.ackDue = 0;
    }
    pull(ch);
    if (ch.closing && out(usb_frame::make('c', ch.id))) drop(ch);
  }
}

void task(void *) {
  std::deque<usb_frame::Frame> in;
  std::string name;
  for (;;) {
    bool spoiled = false;
    xSemaphoreTake(g_lock, portMAX_DELAY);
    in.swap(g_inbox);
    spoiled = g_spoiled;
    g_spoiled = false;
    if (name != g_name) name = g_name;
    xSemaphoreGive(g_lock);
    if (spoiled) {
      // Spoiled on the way. Which connection it was for can't be told, and one with a piece
      // missing would carry on garbled: every open one is closed instead (the page asks again).
      for (Channel &ch : g_ch)
        if (ch.on) ch.closing = true;
    }
    for (const usb_frame::Frame &f : in) handle(f, millis());
    in.clear();
    step(millis(), name);
    vTaskDelay(1);
  }
}

}  // namespace

void lineIn(const std::string &text, uint32_t) {
  usb_frame::Frame f;
  const bool ok = usb_frame::parse(text, f);
  if (!g_task) {
    if (!ok) return;  // (noise before any laptop)
    g_lock = xSemaphoreCreateMutex();
    if (!g_lock) return;
    // on the loop's core and at its priority: it runs whenever the loop waits (as it does while
    // the web server writes), and gives way between passes
    if (xTaskCreatePinnedToCore(task, "usb_link", 6144, nullptr, 1, &g_task, 1) != pdPASS) {
      g_task = nullptr;
      return;
    }
  }
  xSemaphoreTake(g_lock, portMAX_DELAY);
  if (!ok) g_spoiled = true;
  else if (g_inbox.size() < 64) g_inbox.push_back(std::move(f));
  else g_spoiled = true;  // (a frame left out would garble its connection: all are closed instead)
  xSemaphoreGive(g_lock);
}

void loop(uint32_t, const char *name) {
  if (!g_task || !name) return;
  xSemaphoreTake(g_lock, portMAX_DELAY);
  if (g_name != name) g_name = name;
  xSemaphoreGive(g_lock);
}

}  // namespace usb_link
