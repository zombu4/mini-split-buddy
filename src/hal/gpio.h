// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// gpio.h - the status LED and the factory-reset button.
#pragma once
#include "inline.h"

namespace hal::gpio {
HAL_INLINE void release(int pin);  // back to an input
HAL_INLINE void output(int pin);
HAL_INLINE void write(int pin, bool high);
HAL_INLINE void buttonInput(int pin);    // with the pull resistor that holds it released
HAL_INLINE bool buttonPressed(int pin);
}

#include "gpio_inl.h"
