// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// AmebaZ2 types of ../net.h.
#pragma once
#include <WiFiClient.h>
#include <WiFiServer.h>

namespace hal::net {
using TcpServer = ::WiFiServer;

// LibreTiny's WiFiClient::setTimeout takes seconds (LwIPClient.cpp); the shared code passes milliseconds, as the
// Arduino Stream interface does. connect() reads the Stream timeout as milliseconds. A write never waits here for
// longer than the socket's own retry, and the shared code writes only what availableForWrite() allows.
class TcpClient : public ::WiFiClient {
 public:
  TcpClient() = default;
  TcpClient(const ::WiFiClient &other) { ::WiFiClient::operator=(other); }
  int setTimeout(uint32_t ms) {
    Stream::setTimeout(ms);
    return 0;
  }
};
}
