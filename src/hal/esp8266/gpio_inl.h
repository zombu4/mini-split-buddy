// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ESP8266 side of ../gpio.h.
#pragma once
#include <Arduino.h>

// GPIO16 has a pull-down only, so a button on it connects to the supply and reads HIGH when pressed.
namespace hal::gpio {
HAL_INLINE void release(int pin) { pinMode(pin, INPUT); }
HAL_INLINE void output(int pin) { pinMode(pin, OUTPUT); }
HAL_INLINE void write(int pin, bool high) { digitalWrite(pin, high ? HIGH : LOW); }
HAL_INLINE void buttonInput(int pin) { pinMode(pin, pin == 16 ? INPUT_PULLDOWN_16 : INPUT_PULLUP); }
HAL_INLINE bool buttonPressed(int pin) { return pin == 16 ? digitalRead(pin) == HIGH : digitalRead(pin) == LOW; }
}
