// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// boot.cpp - see boot.h.
#include "boot.h"
#include "autoname.h"
#include "config.h"
#include "hal/store.h"
#include "onlineprefs.h"
#include "signing.h"
#include "vault.h"

BootMode bootSettings(BootMode mode) {
  const bool stored = configLoad();
  // A chip this image was not built for: nothing is written. A vault that cannot be read with no other copy of the
  // settings: the dongle is not run on defaults, only reachable (hotspot, web pages, updates).
  configHoldWrites(!vaultChipOk());
  if (!vaultChipOk() || vaultHeld()) mode = BOOT_SAFE_DEFAULTS;
  // The settings chosen from the vault or the 1 MB layout's copies go into this layout's copies.
  if (mode == BOOT_NORMAL && stored) configSave();
  if (mode == BOOT_SAFE_DEFAULTS) configDefaults(cfg);  // not saved: stored settings stay
  // A protocol saved before this firmware, or chosen by hand, names the dongle too (autoname.h).
  if (mode == BOOT_NORMAL && autoNameApply(cfg)) configSaveOwn();
  return mode;
}

bool factoryReset() {
  // An install or an upload holds the settings writes until its reboot (main.cpp, prepareForFlashWrite). The reset
  // puts the hold back to the boot's value, so a chip this image was not built for stays held. The caller has given up
  // whatever was staged (web.h, discardUpdate).
  configHoldWrites(!vaultChipOk());
  // Before the settings' reset, so that a switch left behind is reported with it.
  const bool prefs = onlinePrefsErase();  // "Require signed firmware" is on again
  signingForget();
  if (!prefs) {
    configFactoryReset();
    return false;
  }
  return configFactoryReset();  // defaults in both vault slots, and the 1 MB copies erased
}
