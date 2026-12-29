// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// AmebaZ2 side of ../store.h on LibreTiny's lt_flash_read / lt_flash_write / lt_flash_erase_block
// (cores/common/base/api/lt_flash.c), which take byte offsets into the whole 2 MB chip.
//
// The firmware's own sectors, between the second image slot and LibreTiny's key-value partition
// (boards/_base/realtek-ambz2-2mb-896k.json: ota1 0x010000+0xE0000, ota2 0x0F0000+0xE0000 ends at 0x1D0000, kvs
// 0x1F8000+0x8000):
//   0x1D0000  settings copy A
//   0x1D1000  settings copy B
//   0x1D2000  boot state (bootstate.h)
//   0x1D5000  the two switches of the online update (onlineprefs.h), behind the boot guard's record (guard_rules.h)
// The first three sectors read all 0xFF in the flash dump of the dongle. erase() and write() refuse every other address,
// so no settings code can reach the bootloader, the partition table, the system data, an image slot, the vendor's data
// at 0x1EB000 and 0x1FC000 or the key-value partition.
#pragma once
#include <libretiny.h>

namespace hal::store {
static const uint32_t OWN_BEGIN = 0x1D0000, OWN_END = 0x1D3000;
static const uint32_t BOOT_OFFSET = 0x1D2000;
static const uint32_t PREFS_OFFSET = 0x1D5000;
static_assert(OWN_BEGIN % SECTOR_SIZE == 0 && OWN_END % SECTOR_SIZE == 0, "sectors");

HAL_INLINE bool ownRange(uint32_t offset, size_t n) {
  return (offset >= OWN_BEGIN && offset < OWN_END && n <= OWN_END - offset) ||
         (offset >= PREFS_OFFSET && offset < PREFS_OFFSET + SECTOR_SIZE && n <= PREFS_OFFSET + SECTOR_SIZE - offset);
}

HAL_INLINE bool hasCopyB() { return true; }
HAL_INLINE uint32_t copyOffset(int copy) { return copy == 0 ? OWN_BEGIN : OWN_BEGIN + SECTOR_SIZE; }

HAL_INLINE bool read(uint32_t offset, uint32_t *to, size_t n) {
  return lt_flash_read(offset, reinterpret_cast<uint8_t *>(to), n) == n;
}
HAL_INLINE bool erase(uint32_t offset) {
  return offset % SECTOR_SIZE == 0 && ownRange(offset, SECTOR_SIZE) && lt_flash_erase_block(offset);
}
HAL_INLINE bool write(uint32_t offset, const uint32_t *from, size_t n) {
  return ownRange(offset, n) && lt_flash_write(offset, reinterpret_cast<const uint8_t *>(from), n) == n;
}

// There is no other layout on this chip.
HAL_INLINE bool wipeLargerLayout() { return true; }
}
