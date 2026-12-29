// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ESP8266 side of ../sys.h.
#pragma once
#include <Arduino.h>
#include <user_interface.h>  // REASON_DEFAULT_RST

namespace hal::sys {
HAL_INLINE uint32_t chipId() { return ESP.getChipId(); }
HAL_INLINE uint32_t freeHeap() { return ESP.getFreeHeap(); }
HAL_INLINE uint32_t maxFreeBlock() { return ESP.getMaxFreeBlockSize(); }
HAL_INLINE uint32_t flashChipSize() { return ESP.getFlashChipRealSize(); }
HAL_INLINE uint32_t sketchSize() { return ESP.getSketchSize(); }
HAL_INLINE void restart() { ESP.restart(); }
HAL_INLINE bool powerOn() { return ESP.getResetInfoPtr()->reason == REASON_DEFAULT_RST; }
}
