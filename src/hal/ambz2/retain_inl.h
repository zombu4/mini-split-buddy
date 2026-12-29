// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// AmebaZ2 side of ../retain.h: the two records live in the boot-state sector (bootstate.h). As on a chip with RAM
// that keeps its content over a restart, they are dropped at power-on.
#pragma once
#include "bootstate.h"

namespace hal::retain {
HAL_INLINE bool readCleanRecord(CleanRecord &r) { r = ambz2boot::record().clean; return true; }
HAL_INLINE bool readCleanRun(CleanRun &r) { r = ambz2boot::record().run; return true; }
HAL_INLINE void writeCleanRecord(CleanRecord &r) { ambz2boot::record().clean = r; ambz2boot::save(); }
HAL_INLINE void writeCleanRun(CleanRun &r) { ambz2boot::record().run = r; ambz2boot::save(); }
}
