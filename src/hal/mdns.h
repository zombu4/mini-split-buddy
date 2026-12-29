// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// mdns.h - the names and services announced on the local network. begin() follows ota::begin(), before any other call:
// a platform whose OTA service runs the responder does nothing in begin() and handle().
#pragma once
#include <cstdint>
#include "inline.h"
#include "mdns_types.h"

namespace hal::mdns {
HAL_INLINE void begin(const char *host);                         // starts the responder under this host name
HAL_INLINE void handle();                                        // every loop() pass
HAL_INLINE void addHttpService(uint16_t port);                   // "http" under the host name
HAL_INLINE Service addService(const char *type, uint16_t port);  // named after the host, renamed with it
HAL_INLINE void setText(Service s, const char *key, const char *value);            // replaces an existing key
HAL_INLINE void rename(const char *host);
HAL_INLINE void announce();
}

#include "mdns_inl.h"
