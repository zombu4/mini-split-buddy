// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// AmebaZ2 side of ../sys.h on LibreTiny's lt_* API.
#pragma once
#include <libretiny.h>
#include "bootstate.h"

namespace hal::sys {
uint32_t imageBytes();  // sys.cpp

HAL_INLINE uint32_t chipId() { return lt_cpu_get_mac_id(); }
HAL_INLINE uint32_t freeHeap() { return lt_heap_get_free(); }
HAL_INLINE uint32_t maxFreeBlock() { return 0; }
HAL_INLINE uint32_t flashChipSize() { return lt_flash_get_size(); }
HAL_INLINE uint32_t sketchSize() { return imageBytes(); }
HAL_INLINE void restart() { ambz2boot::restartDeliberately(); }
HAL_INLINE bool powerOn() { return lt_get_reboot_reason() == REBOOT_REASON_POWER; }
}
