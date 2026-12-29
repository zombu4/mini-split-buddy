// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ESP8266 side of ../ota.h.
#pragma once
#include <ArduinoOTA.h>
#ifdef MSB_ONLINE_UPDATE
void otaEnded();  // upload.h
#endif

// ArduinoOTA also runs the mDNS responder: begin() starts it with the hostname, handle() updates it.
namespace hal::ota {
template <void (*Started)(int), void (*Progress)(unsigned int, unsigned int), void (*Failed)()>
HAL_INLINE void begin(const char *hostname, const char *password) {
  ArduinoOTA.setPort(8266);
  ArduinoOTA.setHostname(hostname);
  if (password[0]) ArduinoOTA.setPassword(password);
  ArduinoOTA.setRebootOnSuccess(true);
  ArduinoOTA.onStart([]() { Started(ArduinoOTA.getCommand()); });
  ArduinoOTA.onProgress(Progress);
#ifdef MSB_ONLINE_UPDATE
  ArduinoOTA.onEnd([]() { otaEnded(); });
#endif
  ArduinoOTA.onError([](ota_error_t) { Failed(); });
  ArduinoOTA.begin(true);  // also starts mDNS with the hostname
}
HAL_INLINE void handle() { ArduinoOTA.handle(); }
}
