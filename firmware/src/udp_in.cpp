#include "udp_in.h"

#include <lwip/sockets.h>

namespace aether {

bool UdpIn::begin(uint16_t port) {
  stop();
  fd_ = lwip_socket(AF_INET, SOCK_DGRAM, 0);
  if (fd_ < 0) return false;
  int yes = 1;
  lwip_setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
  lwip_setsockopt(fd_, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));  // the node list is sent to everyone
  struct sockaddr_in a = {};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  a.sin_addr.s_addr = INADDR_ANY;
  if (lwip_bind(fd_, reinterpret_cast<struct sockaddr *>(&a), sizeof(a)) < 0) {
    stop();
    return false;
  }
  lwip_fcntl(fd_, F_SETFL, O_NONBLOCK);
  return true;
}

bool UdpIn::beginMulticast(IPAddress group, uint16_t port) {
  if (!begin(port)) return false;
  struct ip_mreq m = {};
  m.imr_multiaddr.s_addr = static_cast<uint32_t>(group);
  m.imr_interface.s_addr = INADDR_ANY;
  if (lwip_setsockopt(fd_, IPPROTO_IP, IP_ADD_MEMBERSHIP, &m, sizeof(m)) < 0) {
    stop();
    return false;
  }
  return true;
}

void UdpIn::stop() {
  if (fd_ >= 0) lwip_close(fd_);
  fd_ = -1;
}

int UdpIn::read(uint8_t *buf, size_t size, IPAddress &from) {
  if (fd_ < 0) return 0;
  struct sockaddr_in a = {};
  socklen_t al = sizeof(a);
  const int n = lwip_recvfrom(fd_, buf, size, MSG_DONTWAIT, reinterpret_cast<struct sockaddr *>(&a), &al);
  if (n <= 0) return 0;
  from = IPAddress(a.sin_addr.s_addr);
  return n;
}

int UdpIn::recv(uint8_t *buf, size_t size, uint8_t fromIp[4]) {
  IPAddress from;
  const int n = read(buf, size, from);
  if (n > 0)
    for (int i = 0; i < 4; i++) fromIp[i] = from[i];
  return n;
}

bool UdpIn::send(const uint8_t toIp[4], uint16_t port, const uint8_t *data, size_t n) {
  return send(IPAddress(toIp[0], toIp[1], toIp[2], toIp[3]), port, data, n);
}

bool UdpIn::send(IPAddress to, uint16_t port, const uint8_t *data, size_t n) {
  if (fd_ < 0) return false;
  struct sockaddr_in a = {};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  a.sin_addr.s_addr = static_cast<uint32_t>(to);
  return lwip_sendto(fd_, data, n, 0, reinterpret_cast<struct sockaddr *>(&a), sizeof(a)) == static_cast<int>(n);
}

}  // namespace aether
