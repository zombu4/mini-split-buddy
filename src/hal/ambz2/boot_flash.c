// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// boot_flash.c - the SDK's flash calls (flash_api.h) for the boot guard and the update, as LibreTiny's own flash port
// makes them (cores/realtek-amb/base/port/fal_flash_ambz_port.c, on its lt_flash_obj), but usable before fal_init().
// Offsets are into the whole chip. The address limits are boot_guard.cpp's, the only caller. The calls are declared
// here because the SDK's headers do not compile with src/ on the include path (its diag.h hides the SDK's).
#include "boot_flash.h"

typedef struct flash_s flash_t;
extern flash_t lt_flash_obj;
int flash_stream_read(flash_t *obj, uint32_t address, uint32_t len, uint8_t *data);
int flash_stream_write(flash_t *obj, uint32_t address, uint32_t len, uint8_t *data);
void flash_erase_sector(flash_t *obj, uint32_t address);

int msbFlashRead(uint32_t at, uint8_t *to, uint32_t n) { return flash_stream_read(&lt_flash_obj, at, n, to) == 1; }
void msbFlashErase(uint32_t at) { flash_erase_sector(&lt_flash_obj, at); }
int msbFlashWrite(uint32_t at, const uint8_t *from, uint32_t n) {
  return flash_stream_write(&lt_flash_obj, at, n, (uint8_t *)from) == 1;
}

// Strong definition of LibreTiny's weak hook (cores/common/base/lt_main.c calls it before __libc_init_array), here
// because lt_init.h, which the C++ headers include, would make it weak again. No C++ object of this firmware has been
// constructed at this point, and nothing the guard does may need one.
void lt_init_variant(void) { msbGuardBoot(); }
