// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// AmebaZ2 side of ../gpio.h.
#pragma once
#include <Arduino.h>

namespace hal::gpio {
HAL_INLINE void release(int pin) { pinMode(pin, INPUT); }
HAL_INLINE void output(int pin) { pinMode(pin, OUTPUT); }
HAL_INLINE void write(int pin, bool high) { digitalWrite(pin, high ? HIGH : LOW); }
HAL_INLINE void buttonInput(int pin) { pinMode(pin, INPUT_PULLUP); }
HAL_INLINE bool buttonPressed(int pin) { return digitalRead(pin) == LOW; }
}
