// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ntp.h - the time zone and the time server.
#pragma once
#include "inline.h"

namespace hal::ntp {
HAL_INLINE void setZone(const char *rule);                       // a POSIX TZ rule (tzrule.h)
HAL_INLINE void start(const char *rule, const char *server);     // sets the clock from the server from now on
}

#include "ntp_inl.h"
