// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// net.cpp - the parts of ../net.h that need lwIP's socket calls, kept out of the shared translation units.
#include <Arduino.h>

#undef LWIP_COMPAT_SOCKETS
#define LWIP_COMPAT_SOCKETS 0

extern "C" {
#include <lwip/opt.h>
#include <lwip/sockets.h>
#include <lwip/tcp.h>
}

namespace hal::net {
// lwIP reports a TCP socket writable while more than TCP_SNDLOWAT bytes of send buffer are free (opt.h,
// TCP_SNDLOWAT), so that many bytes are taken without waiting.
int socketRoom(int fd) {
  if (fd < 0) return 0;
  fd_set set;
  FD_ZERO(&set);
  FD_SET(fd, &set);
  struct timeval none = {0, 0};
  if (lwip_select(fd + 1, nullptr, &set, nullptr, &none) <= 0 || !FD_ISSET(fd, &set)) return 0;
  return TCP_SNDLOWAT;
}

void clientNoDelay(int fd, bool on) {
  if (fd < 0) return;
  int value = on;
  lwip_setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &value, sizeof(value));
}
}
