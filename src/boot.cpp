// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// boot.cpp - see boot.h.
#include "boot.h"
#include "autoname.h"
#include "config.h"
#include "hal/ota_policy.h"
#include "hal/store.h"
#ifdef MSB_ONLINE_UPDATE
#include "onlineprefs.h"
#include "signing.h"
#endif
#ifdef MSB_LAYOUT_4M
#include "vault.h"
#endif

BootMode bootSettings(BootMode mode) {
#ifdef MSB_LAYOUT_4M
  const bool stored = configLoad();
  // A chip this image was not built for: nothing is written. A vault that cannot be read with no other copy of the
  // settings: the dongle is not run on defaults, only reachable (hotspot, web pages, updates).
  configHoldWrites(!vaultChipOk());
  if (!vaultChipOk() || vaultHeld()) mode = BOOT_SAFE_DEFAULTS;
  // The settings chosen from the vault or the 1 MB layout's copies go into this layout's copies.
  if (mode == BOOT_NORMAL && stored) configSave();
#else
  configLoad();
#endif
  if (mode == BOOT_SAFE_DEFAULTS) hal::ota_policy::sixCrashDefaults(cfg);  // not saved: stored settings stay
  if (hal::ota_policy::settingsLocked()) configHoldWrites(true);  // an image on trial writes no settings
  // A protocol saved before this firmware, or chosen by hand, names the dongle too (autoname.h).
  if (mode == BOOT_NORMAL && autoNameApply(cfg)) configSaveOwn();
  return mode;
}

bool factoryReset() {
#ifdef MSB_ONLINE_UPDATE
  // Before the settings' reset, so that a switch left behind is reported with it.
  const bool prefs = onlinePrefsErase();  // "Require signed firmware" is on again
  signingForget();
  if (!prefs) {
    configFactoryReset();
    return false;
  }
#endif
#ifdef MSB_LAYOUT_4M
  return configFactoryReset();  // defaults in both vault slots, and the 1 MB copies erased
#else
  const bool wiped = hal::store::wipeLargerLayout();
  return configFactoryReset() && wiped;
#endif
}
