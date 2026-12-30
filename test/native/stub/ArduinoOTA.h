// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ArduinoOTA.h stub for the host-side tests: keeps the callbacks for the test to call
// (libraries/ArduinoOTA/ArduinoOTA.h).
#pragma once
#include <Arduino.h>
#include <functional>

enum ota_error_t { OTA_AUTH_ERROR };

struct ArduinoOtaStub {
  std::function<void()> start;
  std::function<void(unsigned int, unsigned int)> progress;
  std::function<void(ota_error_t)> error;
  int command = 0;  // U_FLASH
  void setPort(uint16_t) {}
  void setHostname(const char *) {}
  std::string password;  // the last one set
  void setPassword(const char *p) { password = p; }
  void setRebootOnSuccess(bool) {}
  void onStart(std::function<void()> f) { start = f; }
  void onProgress(std::function<void(unsigned int, unsigned int)> f) { progress = f; }
  void onError(std::function<void(ota_error_t)> f) { error = f; }
  int getCommand() { return command; }
  void begin(bool) {}
  void handle() {}
};
inline ArduinoOtaStub ArduinoOTA;
