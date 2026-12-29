// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// wallclock.h - the time of day.
#pragma once
#include <ctime>
#include "inline.h"

namespace hal::wallclock {
HAL_INLINE time_t now();  // seconds since 1970, UTC; a small number until the clock has been set
}

#include "wallclock_inl.h"
