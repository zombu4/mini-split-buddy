// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// safemode.cpp - AmebaZ2 side of ../../safemode.h: the crash counter in the boot-state sector (bootstate.h). The reset
// reason is LibreTiny's lt_get_reboot_reason() (cores/realtek-ambz2/base/api/lt_device.c), which tells power-on,
// software and watchdog resets apart. It is written once at a boot that has something to count, once when the count is
// cleared after 60 s, and when a record changes.
#include <Arduino.h>
#include <libretiny.h>
#include "../../safemode.h"
#include "../store.h"
#include "bootstate.h"

static const uint32_t CLEAR_AFTER_MS = 60000;
static ambz2boot::Record rec;
static ambz2boot::Record onFlash;
static bool cleared = false;
static_assert(sizeof(ambz2boot::Record) <= hal::store::SECTOR_SIZE, "boot record");

namespace ambz2boot {
Record &record() { return rec; }

void save() {
  seal(rec);
  if (!memcmp(&rec, &onFlash, sizeof(rec))) return;
  if (!hal::store::erase(hal::store::BOOT_OFFSET)) return;
  if (hal::store::write(hal::store::BOOT_OFFSET, reinterpret_cast<const uint32_t *>(&rec), sizeof(rec))) onFlash = rec;
}

void restartDeliberately() {
  rec.flags |= DELIBERATE;
  save();
  lt_reboot();
}
}

BootMode safeModeBegin() {
  if (!hal::store::read(hal::store::BOOT_OFFSET, reinterpret_cast<uint32_t *>(&rec), sizeof(rec)))
    memset(&rec, 0, sizeof(rec));
  onFlash = rec;
  bool write = false;
  const BootMode mode = ambz2boot::onBoot(rec, lt_get_reboot_reason() == REBOOT_REASON_POWER, write);
  if (write) ambz2boot::save();
  return mode;
}

void safeModeLoop() {
  if (!cleared && millis() > CLEAR_AFTER_MS) {
    cleared = true;
    if (rec.crashes != 0) {
      rec.crashes = 0;
      ambz2boot::save();
    }
  }
}

void safeModeForceNext() {
  rec.flags |= ambz2boot::FORCE_SAFE;
  ambz2boot::save();
}

uint32_t safeModeCrashCount() { return rec.crashes; }

// Every restart that was not announced is counted, so the coming one only has to stay unannounced.
void safeModeMarkCrash() {
  if (!(rec.flags & ambz2boot::DELIBERATE)) return;
  rec.flags &= ~ambz2boot::DELIBERATE;
  ambz2boot::save();
}

const char *resetReasonText() {
  switch (lt_get_reboot_reason()) {
    case REBOOT_REASON_POWER: return "power on";
    case REBOOT_REASON_SOFTWARE: return "software restart";
    case REBOOT_REASON_WATCHDOG: return "hardware watchdog";
    case REBOOT_REASON_DEBUGGER: return "debugger";
    default: return "unknown";
  }
}
