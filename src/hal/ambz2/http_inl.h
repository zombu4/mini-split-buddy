// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// AmebaZ2 side of ../http.h.
#pragma once
#include <WebServer.h>
#include <detail/RequestHandler.h>

namespace hal::http {
// LibreTiny's WebServer has no request hook. It asks its handlers in the order they were added whether they take a
// request (Parsing.cpp, canHandle loop), so a handler added before the routes that takes none sees every request.
template <void (*Note)()> struct RequestNoter : ::RequestHandler {
  bool canHandle(HTTPMethod, ::String) override {
    Note();
    return false;
  }
};

template <void (*Note)()> HAL_INLINE void onRequest(Server &s) {
  s.addHandler(new RequestNoter<Note>());
}

// collectHeaders() replaces the list; Authorization is always kept (WebServer.cpp). If-None-Match is read by web.cpp.
HAL_INLINE void collectOriginHeaders(Server &s) {
  static const char *keys[] = {"Origin", "Host", "If-None-Match"};
  s.collectHeaders(keys, 3);
}

// LibreTiny's HTTPUpload does not carry the request's length; the writer takes the size from the file (ota_slot.h).
HAL_INLINE uint32_t requestLength(const Upload &) { return 0; }

// The server writes the body in waiting pieces (paced_server.h).
HAL_INLINE void sendFlashBody(Server &s, int code, const char *type, const uint8_t *data, size_t len) {
  s.send_P(code, type, reinterpret_cast<PGM_P>(data), len);
}

// LibreTiny's WebServer goes on serving: its listener is not the caller's to read.
constexpr bool TAKES_BUSY_REQUESTS = false;
template <class Answer> HAL_INLINE bool serveBusy(Server &, bool, Answer) { return false; }
}
