// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host copy of the interface of LibreTiny's RequestHandler (ext/WebServer/detail/RequestHandler.h).
#pragma once
#include <WebServer.h>

class RequestHandler {
 public:
  virtual ~RequestHandler() {}
  virtual bool canHandle(HTTPMethod, String) { return false; }
  virtual bool canUpload(String) { return false; }
  virtual bool handle(WebServer &, HTTPMethod, String) { return false; }
};
