// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// boot_flash.h - boot_flash.c.
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
int msbFlashRead(uint32_t at, uint8_t *to, uint32_t n);  // non-zero if it succeeded
void msbFlashErase(uint32_t at);                         // the 4 KB sector at at
int msbFlashWrite(uint32_t at, const uint8_t *from, uint32_t n);
void msbGuardBoot(void);  // boot_guard.cpp: the guard, at the start of the chip
#ifdef __cplusplus
}
#endif
