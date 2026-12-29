// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// AmebaZ2 types of ../uart_mode.h.
#pragma once
#include <cstdint>

// The one wiring of this build: the AC link is off, because the pins the dongle wires to the unit are not known.
// acuart.cpp refuses to open a port.
enum UartMode : uint8_t {
  UART_OFF = 0,
};
