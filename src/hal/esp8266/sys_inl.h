// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ESP8266 side of ../sys.h.
#pragma once
#include <Arduino.h>
#include <user_interface.h>  // REASON_DEFAULT_RST
#include <eagle_soc.h>       // READ_PERI_REG
#include "../../cloud_id.h"

namespace hal::sys {
HAL_INLINE uint32_t chipId() { return ESP.getChipId(); }
HAL_INLINE uint32_t freeHeap() { return ESP.getFreeHeap(); }
HAL_INLINE uint32_t maxFreeBlock() { return ESP.getMaxFreeBlockSize(); }
HAL_INLINE uint32_t cpuMhz() { return ESP.getCpuFreqMHz(); }
HAL_INLINE uint32_t flashChipSize() { return ESP.getFlashChipRealSize(); }
HAL_INLINE uint32_t sketchSize() { return ESP.getSketchSize(); }
HAL_INLINE void restart() { ESP.restart(); }
HAL_INLINE bool powerOn() { return ESP.getResetInfoPtr()->reason == REASON_DEFAULT_RST; }
// Read as core_esp8266_features.cpp:54-58 reads eFuse words.
HAL_INLINE void factoryMacWords(uint32_t &w0, uint32_t &w1, uint32_t &w3) {
  w0 = READ_PERI_REG(0x3ff00050);
  w1 = READ_PERI_REG(0x3ff00054);
  w3 = READ_PERI_REG(0x3ff0005c);
}
HAL_INLINE bool factoryMac(uint8_t mac[6]) {
  uint32_t w0, w1, w3;
  factoryMacWords(w0, w1, w3);
  return cloudMacFromWords(w0, w1, w3, mac);
}
}
