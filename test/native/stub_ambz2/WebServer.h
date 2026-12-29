// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host stand-in for LibreTiny's WebServer library, as far as src/hal/ambz2/http_inl.h uses it.
#pragma once
#include <Arduino.h>
#include <vector>

enum HTTPMethod { HTTP_GET, HTTP_POST };
struct HTTPUpload {};
class RequestHandler;
class WebServer {
 public:
  std::vector<RequestHandler *> handlers;
  int status = 0;
  String body;
  void addHandler(RequestHandler *h) { handlers.push_back(h); }
  void send(int code, const char *, const char *text) { status = code; body = text; }
  void collectHeaders(const char **, size_t) {}
};
