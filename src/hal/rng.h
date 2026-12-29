// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// rng.h - the chip's random number source.
#pragma once
#include <cstdint>
#include "inline.h"

namespace hal::rng {
HAL_INLINE uint32_t next();
}

#include "rng_inl.h"
