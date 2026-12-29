// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ESP8266 side of ../http.h.
#pragma once
#include <ESP8266WebServer.h>

namespace hal::http {
template <void (*Note)()> HAL_INLINE void onRequest(Server &s) {
  s.addHook([](const String &, const String &, WiFiClient *, ESP8266WebServer::ContentTypeFunction) {
    Note();
    return ESP8266WebServer::CLIENT_REQUEST_CAN_CONTINUE;
  });
}
HAL_INLINE void collectOriginHeaders(Server &s) { s.collectHeaders("Origin", "Host"); }
HAL_INLINE uint32_t requestLength(const Upload &u) { return u.contentLength; }  // ESP8266WebServer.h:77
}
