// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// boot_guard.cpp - see boot_guard.h. Its Flash, on boot_flash.c, is besides the settings store the only way this build
// erases or writes flash (guard.py).
#include <Arduino.h>
#include <libretiny.h>
#include <memory>
#include <new>
#include "../../config.h"
#include "../../netmgr.h"
#include "../../release_key.h"
#include "../../web.h"
#include "boot_flash.h"
#include "boot_guard.h"
#include "bootstate.h"
#include "selftest.h"
#include "selftest_sig.h"

#ifndef FW_VERSION
#error "FW_VERSION comes from platformio.ini"
#endif

#ifdef FLASH_OTA1_OFFSET
static_assert(ambz2ota::SLOT1 == FLASH_OTA1_OFFSET && ambz2ota::SLOT2 == FLASH_OTA2_OFFSET &&
                  ambz2ota::SLOT_SIZE == FLASH_OTA1_LENGTH && ambz2ota::SLOT_SIZE == FLASH_OTA2_LENGTH,
              "image slots of the board");
#endif

// An older image is what a rollback returns to, so it has to read what a newer one wrote (README, "Releasing"). A
// change of either number stops the build here: first install and keep a release that reads the new layout, then
// change the number.
static_assert(CONFIG_VERSION == 5, "settings layout changed: ship a kept release that reads it first");
static_assert(ambz2ota::GUARD_VERSION == 1 && sizeof(ambz2ota::GuardRecord) == 44,
              "guard record changed: ship a kept release that reads it first");

namespace ambz2guard {
using namespace ambz2ota;

static const uint32_t WATCHDOG_MS = 20000;
static const uint32_t KEEP_RETRY_MS = 60000;  // after a keep that did not succeed
static const uint32_t OWN_BEGIN = BOOT_STATE, OWN_END = GUARD_B + SECTOR;
// The running version, behind the mark an installable image has to carry (slot_image.h).
static const char MARK[] = MSB_GUARD_MARK FW_VERSION;
static const Keys KEYS = {{IMAGE_PUBLIC_KEY}, "generic-rtl8720cf-2mb-896k", "minisplitbuddy-rtl",
                          "minisplitbuddy-rtl-test", RELSIG_RELEASE_KEY, RELSIG_BACKUP_KEY};
static_assert(relVersion(FW_VERSION).ok, "FW_VERSION is not a release version (relsig.h)");

static GuardState run;
static Health health;
static bool lifted = false;
static bool confirmedAtBoot = false;
static bool selfTestFailed = false;
static bool ran = false;
static bool keepFailed = false;
static uint32_t keepFailedAt = 0;
static char otherText[32] = "";  // otherVersion()
static bool otherScanned = false;
static Flash chip;

Flash &flash() { return chip; }
const Keys &keys() { return KEYS; }
const GuardState &state() { return run; }
uint32_t runningRelease() { return relVersion(MARK + sizeof(MSB_GUARD_MARK) - 1).number; }

static bool within(uint32_t at, uint32_t n, uint32_t begin, uint32_t end) {
  return at >= begin && at < end && n <= end - at;
}

static bool writable(uint32_t at, uint32_t n) {
  if (within(at, n, OWN_BEGIN, OWN_END)) return true;
  const int running = lt_ota_dual_get_current();
  if (!knownSlot(running)) return false;
  const uint32_t other = slotOffset(3 - running);
  return within(at, n, other, other + SLOT_SIZE);
}

bool Flash::read(uint32_t at, uint8_t *to, uint32_t n) { return msbFlashRead(at, to, n); }

bool Flash::erase(uint32_t at) {
  if (at % SECTOR || !writable(at, SECTOR)) return false;
  msbFlashErase(at);
  return true;
}

bool Flash::write(uint32_t at, const uint8_t *from, uint32_t n) {
  const int running = lt_ota_dual_get_current();
  const bool typeByte = knownSlot(running) && at == slotOffset(running) + TYPE_OFFSET && n == 4;
  if (!typeByte && !writable(at, n)) return false;
  return msbFlashWrite(at, from, n);
}

void Flash::feed() { lt_wdt_feed(); }

static void boot() {
  lt_wdt_enable(WATCHDOG_MS);
  const bool powerOn = lt_get_reboot_reason() == REBOOT_REASON_POWER;
  const GuardAction action = guardBoot(chip, KEYS, lt_ota_dual_get_current(), powerOn, run);
  lt_wdt_feed();
  confirmedAtBoot = run.confirmed;
  if (action == GUARD_RESTART) lt_reboot();
}

void forgetRolled() {
  GuardRecord r;
  loadGuard(chip, r);
  r.rolled = 0;
  if (storeGuard(chip, r)) run.rolled = 0;
}

bool locked() { return run.trial() && !lifted; }

void liftLock() {
  if (!locked()) return;
  lifted = true;
  configHoldWrites(false);
}

#ifdef MSB_TEST_HANG_CTOR
// Test build for the on-site check of a hang before setup(). Never released.
static struct HangInConstructor {
  HangInConstructor() {
    static volatile uint32_t turns = 0;
    for (;;) turns = turns + 1;
  }
} hangInConstructor;
#endif

void bootStep() {
#ifdef MSB_TEST_HANG_SETUP
  static volatile uint32_t turns = 0;
  for (;;) turns = turns + 1;  // test build: never released
#endif
  lt_wdt_feed();
}

// What the firmware changed by itself while the writes were held (a detected protocol and its name, the self clean's
// dates) is in cfg only; it is saved once the image is kept.
static void saveHeld() {
  std::unique_ptr<Config> stored(new (std::nothrow) Config);
  if (!stored) return;
  if (configReadStored(*stored) && !memcmp(stored.get(), &cfg, offsetof(Config, crc))) return;
  configSaveOwn();
}

// Tried again KEEP_RETRY_MS after a failure: a lack of memory can pass, and a failing flash write is not repeated on
// every loop() pass.
static void keep() {
  const bool wasLocked = locked();
  keepFailed = true;
  keepFailedAt = millis();
  // The writer has to install a file into a model in RAM, or this image could not take the next update.
  selfTestFailed = !writerSelfTest(KEYS, SELFTEST_STATEMENT_A, SELFTEST_STATEMENT_B);
  if (selfTestFailed) return;
  lt_wdt_feed();
  if (guardConfirm(chip, run) && wasLocked) {
    configHoldWrites(false);
    saveHeld();
  }
}

void loopStep() {
#ifdef MSB_TEST_HANG_LOOP
  static volatile uint32_t turns = 0;
  for (;;) turns = turns + 1;  // test build: never released
#endif
#ifdef MSB_TEST_HARDFAULT
  __builtin_trap();  // test build: never released
#endif
  const uint32_t now = millis();
#ifdef MSB_TEST_CRASH_AFTER_KEEP
  if (confirmedAtBoot && now >= 30000) __builtin_trap();  // test build: never released
#endif
  uploadLoop();
#ifdef MSB_TEST_NEVER_KEEPS
  const bool healthy = false;  // test build: never released
#else
  const bool healthy = gBootMode == BOOT_NORMAL && netStaConnected();
#endif
  health.update(now, healthy);
  if (!knownSlot(run.running)) return;
  if (!run.confirmed && (!keepFailed || now - keepFailedAt >= KEEP_RETRY_MS) && health.due(now, diagHttpSeen()))
    keep();
  if (run.trial() && now >= health.restartAt()) ambz2boot::restartDeliberately();
  if (run.confirmed && !ran && now >= RAN_MS) {
    ran = true;
    guardRan(chip);
  }
}

// The version behind the mark of the image in the other slot, "" if it holds none. Scanned once.
static const char *otherVersion() {
  char *const version = otherText;
  if (otherScanned) return version;
  otherScanned = true;
  const int other = 3 - run.running;
  if (!slotLooksValid(chip, KEYS, other)) return version;
  const uint32_t base = slotOffset(other);
  const size_t prefix = sizeof(MSB_GUARD_MARK) - 1;
  uint8_t chunk[256 + sizeof(MSB_GUARD_MARK) + sizeof(otherText)];
  const size_t overlap = sizeof(chunk) - 256;
  memset(chunk, 0, sizeof(chunk));
  for (uint32_t at = 0; at < SLOT_SIZE; at += 256) {
    memmove(chunk, chunk + 256, overlap);
    if (!chip.read(base + at, chunk + overlap, 256)) return version;
    if (!(at % SECTOR)) chip.feed();
    for (size_t i = 0; i < 256; i++) {
      if (memcmp(chunk + i, MARK, prefix) || chunk[i + prefix] < '0' || chunk[i + prefix] > '9') continue;
      size_t n = 0;
      while (n + 1 < sizeof(otherText) && chunk[i + prefix + n] >= 0x20 && chunk[i + prefix + n] < 0x7F &&
             chunk[i + prefix + n] != '"' && chunk[i + prefix + n] != '\\') {
        version[n] = static_cast<char>(chunk[i + prefix + n]);
        n++;
      }
      version[n] = 0;
      // The writer's self-test image in the same build carries the mark with "0" (selftest.h), at a lower address.
      if (relVersion(version).ok) return version;
      version[0] = 0;
    }
  }
  return version;
}

void appendInfo(std::string &j) {
  const uint32_t now = millis();
  const bool known = knownSlot(run.running);
  j += ",\"update\":{\"slot\":" + std::to_string(run.running);
  j += std::string(",\"version\":\"") + (MARK + sizeof(MSB_GUARD_MARK) - 1) + "\"";
  const char *other = known ? otherVersion() : "";
  j += ",\"other_version\":" + (other[0] ? "\"" + std::string(other) + "\"" : std::string("null"));
  j += std::string(",\"confirmed\":") + (run.confirmed ? "true" : "false");
  j += std::string(",\"trial\":") + (run.trial() ? "true" : "false");
  j += std::string(",\"locked\":") + (locked() ? "true" : "false");
  const int32_t left = health.left(now);
  j += ",\"keep_in_s\":" +
       (run.confirmed || left < 0 || selfTestFailed ? std::string("null") : std::to_string((left + 999) / 1000));
  const uint32_t restartAt = health.restartAt();
  j += ",\"restart_in_s\":" +
       (run.trial() ? std::to_string(now >= restartAt ? 0 : (restartAt - now) / 1000) : std::string("null"));
  j += std::string(",\"self_test_failed\":") + (selfTestFailed ? "true" : "false");
  j += std::string(",\"rolled_back\":") + (run.rolled ? "true" : "false");
  j += std::string(",\"login_set\":") + (cfg.web_user[0] ? "true" : "false");
  j += "}";
}
}

extern "C" void msbGuardBoot() { ambz2guard::boot(); }
