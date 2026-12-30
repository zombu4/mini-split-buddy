// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// tls_read.h - hal::tls::read() of tls.cpp over the core's WiFiClientSecure. Free of the core, so that the host tests
// run it over a model of that client. Client has available(), connected() and read(uint8_t *, size_t).
#pragma once
#include <cstddef>
#include <cstdint>

namespace tlsread {
// The bytes read, 0 none yet, -1 closed or failed with nothing left. closeSeen: kept for one connection; late grows by
// the bytes read once the close has been seen.
template <class Client> int read(Client &client, uint8_t *to, size_t n, bool &closeSeen, uint32_t &late) {
  int have = client.available();
  bool open = true;
  if (have <= 0) {
    open = client.connected();
    if (!open) {
      // available() yields after its look at what was received, and connected() is false once the server has closed,
      // whatever is still unread: bytes that arrived with the close are found by a second look.
      closeSeen = true;
      have = client.available();
    }
  }
  if (have > 0) {
    const int got = client.read(to, static_cast<size_t>(have) < n ? have : n);
    if (closeSeen && got > 0) late += got;
    return got;
  }
  return open ? 0 : -1;
}
}
