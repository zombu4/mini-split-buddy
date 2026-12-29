// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ESP8266 side of ../ntp.h.
#pragma once
#include <Arduino.h>
#include <time.h>

namespace hal::ntp {
HAL_INLINE void setZone(const char *rule) { setTZ(rule); }
HAL_INLINE void start(const char *rule, const char *server) { configTime(rule, server); }
}
