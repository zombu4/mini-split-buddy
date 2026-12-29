// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ESP8266 types of ../http.h.
#pragma once
#include <ESP8266WebServer.h>

namespace hal::http {
using Server = ESP8266WebServer;
using Upload = HTTPUpload;
}
