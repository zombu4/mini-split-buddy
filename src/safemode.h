// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// safemode.h - crash-loop detection so the device always stays updatable.
// A record in RTC user memory (block offset 96, past the 32 blocks eboot's OTA command uses) counts
// consecutive crash resets (hardware WDT, exception, soft WDT). It is cleared after 60 s of uptime.
//   >= 3 crash resets in a row: safe mode with stored settings (WiFi, web UI, OTA only)
//   >= 6 crash resets in a row: safe mode with compiled default settings
#pragma once
#include <Arduino.h>

enum BootMode : uint8_t { BOOT_NORMAL = 0, BOOT_SAFE = 1, BOOT_SAFE_DEFAULTS = 2 };

BootMode safeModeBegin();     // call first in setup()
void safeModeLoop();          // clears the counter after 60 s uptime
void safeModeForceNext();     // next reboot enters safe mode (web UI button)
uint32_t safeModeCrashCount();
void safeModeMarkCrash();     // count the coming restart as a crash (RTC write only; any context)
const char *resetReasonText();
