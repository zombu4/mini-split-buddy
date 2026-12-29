// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// AmebaZ2 side of ../ota.h: no developer tool pushes updates to this chip (there is no ArduinoOTA). Updates over the
// network go through the web page (upload.cpp).
#pragma once

namespace hal::ota {
template <void (*Started)(int), void (*Progress)(unsigned int, unsigned int), void (*Failed)()>
HAL_INLINE void begin(const char *, const char *) {}
HAL_INLINE void handle() {}
}
