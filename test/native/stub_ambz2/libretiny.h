// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host stand-in for LibreTiny's lt_* API, as far as src/hal/ambz2/ uses it in the host tests: a 2 MB flash chip in
// RAM that, like NOR flash, only clears bits on a write.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

struct FakeLt {
  static const uint32_t SIZE = 0x200000;
  uint8_t mem[SIZE];
  int erases = 0, writes = 0;
  bool eraseFails = false, writeFails = false, readFails = false;
  long writeLimit = -1;  // bytes the next write stores before the power goes, -1 for all
};
extern FakeLt fakeLt;

inline uint32_t lt_flash_read(uint32_t offset, uint8_t *data, size_t length) {
  if (fakeLt.readFails || offset + length > FakeLt::SIZE) return 0;
  memcpy(data, fakeLt.mem + offset, length);
  return length;
}
inline bool lt_flash_erase_block(uint32_t offset) {
  fakeLt.erases++;
  if (fakeLt.eraseFails || offset >= FakeLt::SIZE) return false;
  memset(fakeLt.mem + (offset & ~0xFFFu), 0xFF, 4096);
  return true;
}
inline uint32_t lt_flash_write(uint32_t offset, const uint8_t *data, size_t length) {
  fakeLt.writes++;
  if (fakeLt.writeFails || offset + length > FakeLt::SIZE) return 0;
  const size_t n = fakeLt.writeLimit >= 0 && static_cast<size_t>(fakeLt.writeLimit) < length ? fakeLt.writeLimit : length;
  for (size_t i = 0; i < n; i++) fakeLt.mem[offset + i] &= data[i];
  return n;
}
inline uint32_t lt_cpu_get_mac_id() { return 0x123456; }
inline uint32_t lt_heap_get_free() { return 100000; }
inline uint32_t lt_flash_get_size() { return FakeLt::SIZE; }

// Reset reason, restart and watchdog (cores/common/base/api/lt_device.h, lt_wdt.h).
enum lt_reboot_reason_t {
  REBOOT_REASON_UNKNOWN, REBOOT_REASON_POWER, REBOOT_REASON_SOFTWARE, REBOOT_REASON_WATCHDOG, REBOOT_REASON_DEBUGGER,
};
struct FakeChip {
  lt_reboot_reason_t reason = REBOOT_REASON_POWER;
  int reboots = 0, watchdogFeeds = 0, delayed = 0;
  uint32_t watchdogMs = 0;  // 0: the watchdog is off
};
inline FakeChip fakeChip;
inline lt_reboot_reason_t lt_get_reboot_reason() { return fakeChip.reason; }
inline void lt_reboot() { fakeChip.reboots++; }
inline bool lt_wdt_enable(uint32_t timeout) { fakeChip.watchdogMs = timeout; return true; }
inline void lt_wdt_feed() { fakeChip.watchdogFeeds++; }
inline void lt_wdt_disable() { fakeChip.watchdogMs = 0; }
// The slot the boot loader started (cores/common/base/api/lt_ota.h).
inline uint8_t fakeRunningSlot = 1;
inline uint8_t lt_ota_dual_get_current() { return fakeRunningSlot; }
inline void delay(uint32_t ms) { fakeChip.delayed += ms; }
