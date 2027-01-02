// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Client.h stub for the host-side test of the cloud link: the connection as cloud.cpp and the MQTT client use it
// (the core's cores/esp8266/Client.h).
#pragma once
#include <cstddef>
#include <cstdint>

class Client {
 public:
  virtual ~Client() = default;
  virtual int available() = 0;
  virtual int read(uint8_t *to, size_t n) = 0;
  virtual size_t write(const uint8_t *data, size_t n) = 0;
  virtual uint8_t connected() = 0;
};
