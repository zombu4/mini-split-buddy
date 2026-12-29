// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ESP8266 side of ../wallclock.h.
#pragma once
#include <time.h>

namespace hal::wallclock {
HAL_INLINE time_t now() { return time(nullptr); }
}
