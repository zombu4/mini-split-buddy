// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// store.h - the flash the settings copies are kept in (config.h). Every address is a byte offset into the flash; an
// erase takes the 4 KB block that starts at it, and read and write lengths are multiples of 4.
#pragma once
#include <cstddef>
#include <cstdint>
#include "inline.h"

namespace hal::store {
static const uint32_t SECTOR_SIZE = 4096;
HAL_INLINE bool hasCopyB();               // false: the layout has no sector for the second copy
HAL_INLINE uint32_t copyOffset(int copy);  // where copy 0 (A) or 1 (B) of this layout is
#if defined(MSB_LAYOUT_4M) || defined(MSB_TRANSITION)
HAL_INLINE uint32_t otherCopyOffset(int copy);  // where the other flash layout keeps its copy
#endif
HAL_INLINE bool read(uint32_t offset, uint32_t *to, size_t n);
HAL_INLINE bool erase(uint32_t offset);
HAL_INLINE bool write(uint32_t offset, const uint32_t *from, size_t n);
#ifndef MSB_LAYOUT_4M
// Erases what a stay in a layout for a larger chip left behind, which holds passwords. False if something may not be
// erased.
HAL_INLINE bool wipeLargerLayout();
#endif
}

#include "store_inl.h"
