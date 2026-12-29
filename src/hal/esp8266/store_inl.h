// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ESP8266 side of ../store.h.
#pragma once
#include <Arduino.h>
#include <flash_hal.h>            // EEPROM_start, FS_PHYS_ADDR, FS_PHYS_SIZE (lines 71, 79-80)
#include <spi_flash_geometry.h>   // SPI_FLASH_SEC_SIZE (line 14)
#include "../../flashwide.h"

// Copy 0 (A) is the EEPROM sector, numbered as the core's EEPROM library does (EEPROM.cpp:42). Copy 1 (B) is the last
// sector of the filesystem area. That area is written only by a filesystem upload (Updater.cpp:140-158, command
// U_FS): this firmware has no filesystem and upload.cpp refuses such an upload over the network. A firmware upload is
// staged below FS_start (Updater.cpp:124-126).
//
// Flash is accessed with the calls EEPROM.cpp makes (lines 68 and 134-135: flashRead, flashEraseSector, flashWrite,
// with no interrupt masking around them). flashRead takes only word-aligned lengths (Esp.cpp:928-931).
namespace hal::store {
static_assert(SECTOR_SIZE == SPI_FLASH_SEC_SIZE, "sector size");

// False with a linker script that has no filesystem area: the sector below the EEPROM one is then not free.
HAL_INLINE bool hasCopyB() { return FS_PHYS_SIZE >= SPI_FLASH_SEC_SIZE; }

HAL_INLINE uint32_t copyOffset(int copy) {
  if (copy == 0) return (EEPROM_start - 0x40200000) / SPI_FLASH_SEC_SIZE * SPI_FLASH_SEC_SIZE;
  return ((FS_PHYS_ADDR + FS_PHYS_SIZE) / SPI_FLASH_SEC_SIZE - 1) * SPI_FLASH_SEC_SIZE;
}

#ifdef MSB_ONLINE_UPDATE
// The two switches of the online update (onlineprefs.h): above _FS_end and the vault's zone, below the SDK's sectors.
static const uint32_t PREFS_OFFSET = 0x3F8000;
#endif

#ifdef MSB_LAYOUT_4M
// The two sectors the 1 MB layout has its copies in (eagle.flash.1m64.ld: EEPROM 0xFB000, the last filesystem sector
// below it). They are read by configReadOld() and erased by a factory reset; nothing else here writes them.
HAL_INLINE uint32_t otherCopyOffset(int copy) { return copy == 0 ? 0xFB000 : 0xFA000; }
#elif defined(MSB_TRANSITION)
// The two sectors the 4 MB layout has its copies in (ld/eagle.flash.4m.vault.ld). configReadNew() reads them.
HAL_INLINE uint32_t otherCopyOffset(int copy) { return copy == 0 ? 0x3FB000 : 0x3EF000; }
#endif

HAL_INLINE bool read(uint32_t offset, uint32_t *to, size_t n) { return ESP.flashRead(offset, to, n); }
HAL_INLINE bool erase(uint32_t offset) { return ESP.flashEraseSector(offset / SPI_FLASH_SEC_SIZE); }
HAL_INLINE bool write(uint32_t offset, const uint32_t *from, size_t n) { return ESP.flashWrite(offset, from, n); }

#ifndef MSB_LAYOUT_4M
// The 4 MB layout's settings copies (0x3EF000, 0x3FB000) and the vault slots (0x3F6000, 0x3F7000). A sector is erased
// if one of its first two words is programmed (a torn vault write leaves the first blank).
HAL_INLINE bool wipeLargerLayout() {
  if (ESP.getFlashChipRealSize() < 0x400000) return true;
  static const uint16_t SECTORS[] = {0x3EF, 0x3F6, 0x3F7, 0x3FB};
  bool ok = true;
  for (uint16_t sector : SECTORS) {
    uint32_t head[2];
    Wide w;
    if (!ESP.flashRead(sector * 4096u, head, sizeof(head)))
      ok = false;
    else if ((head[0] & head[1]) != 0xFFFFFFFF && !ESP.flashEraseSector(sector))
      ok = false;
  }
  return ok;
}
#endif
}
