// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// boot.h - what the regular and the 4 MB firmware do with the stored settings at boot and at a factory reset.
#pragma once
#include <Arduino.h>
#include "safemode.h"

// Loads cfg for a boot in mode and returns the mode to run in: the 4 MB build falls to BOOT_SAFE_DEFAULTS on a chip it
// was not built for and with a vault that cannot be read (vaultHeld).
BootMode bootSettings(BootMode mode);
// configFactoryReset(); in the regular build also erases what a stay in the 4 MB layout left above 1 MB, which holds
// passwords. False if something may not be erased.
bool factoryReset();
