// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ESP8266 side of ../mdns.h.
#pragma once
#include <ESP8266mDNS.h>

namespace hal::mdns {
// The responder is ArduinoOTA's (ota_inl.h): ota::begin() starts it with the host name, ota::handle() updates it.
HAL_INLINE void begin(const char *) {}
HAL_INLINE void handle() {}
// The two calls differ: the three argument form registers under the host name of this moment (LEAmDNS.cpp:293-298), a
// nullptr instance name follows a rename.
HAL_INLINE void addHttpService(uint16_t port) { MDNS.addService("http", "tcp", port); }
HAL_INLINE Service addService(const char *type, uint16_t port) { return MDNS.addService(nullptr, type, "tcp", port); }
HAL_INLINE void setText(Service s, const char *key, const char *value) { MDNS.addServiceTxt(s, key, value); }
HAL_INLINE void rename(const char *host) { MDNS.setHostname(host); }
HAL_INLINE void announce() { MDNS.announce(); }
}
