// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// flash_hal.h stub for the host-side tests: the flash layout config.cpp takes from the linker script, with the
// values of the core's eagle.flash.1m64.ld (_FS_start line 16, _FS_end line 17, _EEPROM_start line 20).
#pragma once
#include <cstdint>

#ifdef MSB_LAYOUT_4M
// ld/eagle.flash.4m.vault.ld
#define FS_start (static_cast<uint32_t>(0x40500000))
#define FS_end (static_cast<uint32_t>(0x405F0000))
#define EEPROM_start (static_cast<uint32_t>(0x405FB000))
#else
#define FS_start (static_cast<uint32_t>(0x402EB000))
#define FS_end (static_cast<uint32_t>(0x402FB000))
#define EEPROM_start (static_cast<uint32_t>(0x402FB000))
#endif
// As in core cores/esp8266/flash_hal.h:79-80.
#define FS_PHYS_ADDR ((uint32_t)FS_start - 0x40200000)
#define FS_PHYS_SIZE ((uint32_t)(FS_end - FS_start))
