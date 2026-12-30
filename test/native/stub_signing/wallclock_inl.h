// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Stands in for the ESP8266 side of ../../src/hal/wallclock.h: a clock the test sets.
#pragma once
#include <ctime>

inline time_t fakeWall = 0;
namespace hal::wallclock {
HAL_INLINE time_t now() { return fakeWall; }
}
