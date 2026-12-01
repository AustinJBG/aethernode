// A UDP socket read straight into the caller's buffer, without waiting and without the heap.
// The inputs (sACN, Art-Net, OSC, the node list) are asked for a packet on every pass of the loop,
// and WiFiUDP takes and frees a 1,460-byte block each time it's asked, packet or not: thousands of
// times a second on a chip with a few tens of KB free, which is what split its memory into pieces
// too small to use. A packet bigger than the buffer is cut to fit and the rest dropped.
#pragma once

#include <Arduino.h>
#include <IPAddress.h>

#include "aether/hal.h"

namespace aether {

class UdpIn : public UdpSocket {
 public:
  bool begin(uint16_t port);
  bool beginMulticast(IPAddress group, uint16_t port);  // also takes packets sent straight to the node
  void stop();
  bool isOpen() const { return fd_ >= 0; }
  // The next waiting packet: its length (at most `size`), or 0 if there is none
  int read(uint8_t *buf, size_t size, IPAddress &from);
  bool send(IPAddress to, uint16_t port, const uint8_t *data, size_t n);
  // (UdpSocket: NodeCore::pollUdp)
  int recv(uint8_t *buf, size_t size, uint8_t fromIp[4]) override;
  bool send(const uint8_t toIp[4], uint16_t port, const uint8_t *data, size_t n) override;

 private:
  int fd_ = -1;
};

}  // namespace aether
