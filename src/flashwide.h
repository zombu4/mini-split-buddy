// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// flashwide.h - access above the size the running image's header names.
#pragma once
#include <Arduino.h>
extern "C" {
#include <spi_flash.h>  // flashchip (tools/sdk/include/spi_flash.h:49)
}

// The ROM's flash routines take their bound from flashchip->chip_size, which is the size the running image's header
// gives. It is set to 4 MB while one of these lives; nothing may yield in between.
struct Wide {
  uint32_t was;
  Wide() : was(flashchip->chip_size) { flashchip->chip_size = 0x400000; }
  ~Wide() { flashchip->chip_size = was; }
};
