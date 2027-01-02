// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// boot.h - what the firmware does with the stored settings at boot and at a factory reset.
#pragma once
#include <Arduino.h>
#include "safemode.h"

// Loads cfg for a boot in mode and returns the mode to run in: BOOT_SAFE_DEFAULTS on a chip the image was not built
// for and with a vault that cannot be read (vaultHeld).
BootMode bootSettings(BootMode mode);
// The online update's switches and the cloud link's record are erased and then configFactoryReset(). False if something may not be erased.
bool factoryReset();
