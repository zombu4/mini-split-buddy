// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// AmebaZ2 side of ../rng.h. LibreTiny's lt_rand_bytes() is rand() (cores/common/base/api/lt_utils.c); the microsecond
// count at the time of the call is mixed in. It is not a hardware random source; the shared code uses the number only
// to start the command sequence.
#pragma once
#include <Arduino.h>
#include <libretiny.h>

namespace hal::rng {
HAL_INLINE uint32_t next() {
  uint32_t value;
  lt_rand_bytes(reinterpret_cast<uint8_t *>(&value), sizeof(value));
  return value ^ (static_cast<uint32_t>(micros()) * 0x9E3779B9u);
}
}
