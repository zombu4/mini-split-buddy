// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// The connection for test_webparser.cpp: bytes that arrive at set times of the fake clock, and a peer that can leave.
#pragma once
#include <Arduino.h>
#include <utility>
#include <vector>

class WiFiClient {
 public:
  std::vector<std::pair<uint32_t, uint8_t>> in;  // (arrival time, byte), in order
  size_t at = 0;
  uint32_t leftAt = UINT32_MAX;                   // from then on the peer is gone

  void send(const std::string &bytes, uint32_t when = 0) {
    for (const char c : bytes) in.push_back({when, static_cast<uint8_t>(c)});
  }
  int available() {
    size_t n = at;
    while (n < in.size() && in[n].first <= fake_ms) n++;
    return static_cast<int>(n - at);
  }
  int read() { return available() ? in[at++].second : -1; }
  uint8_t connected() { return fake_ms < leftAt || available() > 0; }
  void flush() {}
};
