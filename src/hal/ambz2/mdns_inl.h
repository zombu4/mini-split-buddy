// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// AmebaZ2 side of ../mdns.h: lwIP's responder (mdns.cpp). LibreTiny's mDNS library can neither replace a TXT value
// nor rename or announce.
#pragma once
#include <cstdint>
#include <string>

namespace hal::mdns {
void responderBegin(const char *host);
void responderHandle();
Entry *responderAdd(const char *type, uint16_t port);
void responderText(Entry *s, const char *key, const char *value);
void responderRename(const char *host);
void responderAnnounce();

HAL_INLINE void begin(const char *host) { responderBegin(host); }
HAL_INLINE void handle() { responderHandle(); }
HAL_INLINE void addHttpService(uint16_t port) { responderAdd("_http", port); }
HAL_INLINE Service addService(const char *type, uint16_t port) {
  const std::string name = std::string("_") + type;
  return responderAdd(name.c_str(), port);
}
HAL_INLINE void setText(Service s, const char *key, const char *value) { responderText(s, key, value); }
HAL_INLINE void rename(const char *host) { responderRename(host); }
HAL_INLINE void announce() { responderAnnounce(); }
}
