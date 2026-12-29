// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host stand-in for FreeRTOS, as far as src/hal/ambz2/diag.cpp uses it.
#pragma once
#include <cstdint>
typedef uint32_t TickType_t;
typedef long BaseType_t;
#define pdTRUE 1
#define pdPASS 1
#define pdMS_TO_TICKS(ms) (static_cast<TickType_t>(ms))
