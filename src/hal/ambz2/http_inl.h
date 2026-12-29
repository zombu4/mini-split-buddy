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

// This image takes no update over the network (upload.cpp) and drives no AC link (acuart.cpp), so the two requests that
// start those are answered here as unknown. A handler added before the routes is asked first (Parsing.cpp). It takes no
// upload: the body of a firmware upload is read and dropped.
struct NotInThisBuild : ::RequestHandler {
  bool canHandle(HTTPMethod method, ::String uri) override {
    return method == HTTP_POST && (uri == "/update" || uri == "/api/detect");
  }
  bool handle(::WebServer &server, HTTPMethod method, ::String uri) override {
    if (!canHandle(method, uri)) return false;
    server.send(404, "application/json", "{\"ok\":false,\"error\":\"not part of this build\"}");
    return true;
  }
};

template <void (*Note)()> HAL_INLINE void onRequest(Server &s) {
  s.addHandler(new RequestNoter<Note>());
  s.addHandler(new NotInThisBuild());
}

// collectHeaders() replaces the list; Authorization is always kept (WebServer.cpp). If-None-Match is read by web.cpp.
HAL_INLINE void collectOriginHeaders(Server &s) {
  static const char *keys[] = {"Origin", "Host", "If-None-Match"};
  s.collectHeaders(keys, 3);
}

// LibreTiny's HTTPUpload does not carry the request's length; no upload is taken here (upload.cpp).
HAL_INLINE uint32_t requestLength(const Upload &) { return 0; }
}
