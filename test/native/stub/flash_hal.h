// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// flash_hal.h stub for the host-side tests: the flash layout config.cpp takes from the linker script, with the
// values of ld/eagle.flash.4m.vault.ld.
#pragma once
#include <cstdint>

#define FS_start (static_cast<uint32_t>(0x40500000))
#define FS_end (static_cast<uint32_t>(0x405F0000))
#define EEPROM_start (static_cast<uint32_t>(0x405FB000))
// As in core cores/esp8266/flash_hal.h:79-80.
#define FS_PHYS_ADDR ((uint32_t)FS_start - 0x40200000)
#define FS_PHYS_SIZE ((uint32_t)(FS_end - FS_start))
