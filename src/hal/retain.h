// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// retain.h - small records that survive a restart and are lost on power loss: the two of the weekly self clean
// (cleansched.h). The crash counter (safemode.h) and the run record (diag.h) are interfaces of their own.
#pragma once
#include "../cleansched.h"
#include "inline.h"

namespace hal::retain {
HAL_INLINE bool readCleanRecord(CleanRecord &r);  // false: not read
HAL_INLINE bool readCleanRun(CleanRun &r);
HAL_INLINE void writeCleanRecord(CleanRecord &r);
HAL_INLINE void writeCleanRun(CleanRun &r);
}

#include "retain_inl.h"
