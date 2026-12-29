// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// AmebaZ2 side of ../wallclock.h. LibreTiny implements gettimeofday() on millis() (cores/common/arduino/src/posix/
// time.c).
#pragma once
#include <sys/time.h>

namespace hal::wallclock {
HAL_INLINE time_t now() {
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  return tv.tv_sec;
}
}
