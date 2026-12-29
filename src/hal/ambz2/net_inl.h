// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// AmebaZ2 side of ../net.h.
#pragma once

namespace hal::net {
int socketRoom(int fd);  // net.cpp

HAL_INLINE void setNoDelay(TcpServer &s, bool on) { s.setNoDelay(on); }  // after begin(), which resets it
HAL_INLINE bool hasClient(TcpServer &s) { return s.hasClient(); }
HAL_INLINE TcpClient accept(TcpServer &s) { return TcpClient(s.accept()); }
void clientNoDelay(int fd, bool on);
HAL_INLINE void setNoDelay(TcpClient &c, bool on) { clientNoDelay(c.fd(), on); }
// A write returns as soon as lwIP has copied the bytes (lwip_send), in both settings.
HAL_INLINE void setSync(TcpClient &, bool) {}
HAL_INLINE void stopWithin(TcpClient &c, unsigned) { c.stop(); }  // the close does not wait (LwIPClient.cpp)
HAL_INLINE int availableForWrite(TcpClient &c) { return socketRoom(c.fd()); }
HAL_INLINE String peerText(TcpClient &c) {
  const IPAddress a = c.remoteIP();
  return String(a[0]) + "." + String(a[1]) + "." + String(a[2]) + "." + String(a[3]);
}
}
