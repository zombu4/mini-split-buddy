// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ESP8266 types of ../net.h.
#pragma once
#include <ESP8266WiFi.h>

namespace hal::net {
using TcpServer = ::WiFiServer;
using TcpClient = ::WiFiClient;
}
