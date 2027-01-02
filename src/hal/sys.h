// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// sys.h - facts about the chip and the restart.
#pragma once
#include <cstdint>
#include "inline.h"

namespace hal::sys {
HAL_INLINE uint32_t chipId();         // a number that is the chip's own; names the dongle (autoname.h)
HAL_INLINE uint32_t freeHeap();       // bytes
HAL_INLINE uint32_t maxFreeBlock();   // the heap's largest free block in bytes
HAL_INLINE uint32_t cpuMhz();         // the CPU clock in MHz
HAL_INLINE uint32_t flashChipSize();  // bytes the flash chip really holds
HAL_INLINE uint32_t sketchSize();     // bytes of the running image
HAL_INLINE void restart();
HAL_INLINE bool powerOn();  // this run began because the chip got power, not by any kind of reset
// The three eFuse words the factory MAC is formed from, and the MAC itself (cloud_id.h, cloudMacFromWords). The MAC
// is the one burned into the chip, not the one in use (which software can set). False if it cannot be formed.
HAL_INLINE void factoryMacWords(uint32_t &w0, uint32_t &w1, uint32_t &w3);
HAL_INLINE bool factoryMac(uint8_t mac[6]);
}

#include "sys_inl.h"
