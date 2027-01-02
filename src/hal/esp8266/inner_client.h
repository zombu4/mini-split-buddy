// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// inner_client.h - the core's secure client keeps the connection in an inner object (WiFiClient::_owned); setTimeout()
// of the outer object does not reach it.
#pragma once
#include <WiFiClientSecure.h>

class InnerClient : public WiFiClientSecure {
 public:
  void innerTimeout(unsigned long ms) { _owned->setTimeout(ms); }  // of the TCP connect, among others
};
