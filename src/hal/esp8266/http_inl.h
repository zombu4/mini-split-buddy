// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ESP8266 side of ../http.h.
#pragma once
#include <ESP8266WebServer.h>
#ifndef MSB_WEBSERVER_COPY
#error "this build compiled the core's ESP8266WebServer, not lib/MsbWebServer (platformio.ini, lib_ignore)"
#endif

namespace hal::http {
template <void (*Note)()> HAL_INLINE void onRequest(Server &s) {
  s.addHook([](const String &, const String &, WiFiClient *, ESP8266WebServer::ContentTypeFunction) {
    Note();
    return ESP8266WebServer::CLIENT_REQUEST_CAN_CONTINUE;
  });
}
HAL_INLINE void collectOriginHeaders(Server &s) { s.collectHeaders("Origin", "Host"); }
HAL_INLINE uint32_t requestLength(const Upload &u) { return u.contentLength; }  // ESP8266WebServer.h:77
// The length overload of send_P (ESP8266WebServer-impl.h:524-528), as web.cpp called it before.
HAL_INLINE void sendFlashBody(Server &s, int code, const char *type, const uint8_t *data, size_t len) {
  s.send_P(code, type, reinterpret_cast<PGM_P>(data), len);
}

constexpr bool TAKES_BUSY_REQUESTS = true;
// While busy the listener keeps one connection waiting instead of five (WiFiServer.h, MAX_PENDING_CLIENTS_PER_PORT):
// what waits holds received bytes in the main heap. A request is read, answered and closed within one pass.
template <class Answer> HAL_INLINE bool serveBusy(Server &s, bool busy, Answer answer) {
  static uint8_t backlog = 5;
  const uint8_t want = busy ? 1 : 5;
  WiFiServer &listener = s.getServer();
  // The connection the server still holds, the one whose request began the job: what it has sent goes out, then it
  // is closed.
  if (busy && backlog == 5) {
    WiFiClient &held = s.client();
    if (!held.flush(500)) held.abort();
    else held.stop();
  }
  // Also when listening could not begin: it is tried again until it does.
  if (want != backlog || listener.status() != LISTEN) {
    listener.begin(listener.port(), want);
    backlog = want;
  }
  if (!busy) return false;
  for (int i = 0; i < 2; i++) {
    WiFiClient client = listener.accept();
    if (!client) break;
    answer(client);
    while (client.available()) client.read();  // a body that is not looked at
    if (!client.flush(500)) client.abort();
    else client.stop();
  }
  return true;
}
}
