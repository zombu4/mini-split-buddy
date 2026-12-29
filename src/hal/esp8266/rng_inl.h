// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ESP8266 side of ../rng.h.
#pragma once
#include <Arduino.h>

namespace hal::rng {
HAL_INLINE uint32_t next() { return ESP.random(); }
}
