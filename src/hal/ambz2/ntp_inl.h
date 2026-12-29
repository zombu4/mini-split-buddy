// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// AmebaZ2 side of ../ntp.h: newlib's TZ rule and lwIP's SNTP client, which sets the clock with settimeofday()
// (cores/common/base/config/lwipopts.h, SNTP_SET_SYSTEM_TIME_US).
#pragma once
#include <cstdlib>
#include <ctime>

namespace hal::ntp {
void sntpStart(const char *server);  // ntp.cpp

HAL_INLINE void setZone(const char *rule) {
  setenv("TZ", rule, 1);
  tzset();
}
HAL_INLINE void start(const char *rule, const char *server) {
  setZone(rule);
  sntpStart(server);
}
}
