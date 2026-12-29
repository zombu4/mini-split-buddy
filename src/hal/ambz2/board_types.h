// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// AmebaZ2 types of ../uart_mode.h.
#pragma once
#include <cstdint>

// The one wiring of this board (the original Midea dongle MD_RTL8720_V1.1): UART0, RX on PA13 and TX on PA14, through
// the dongle's 5 V stage to the USB-A plug. The stored value is 0, which the first image of this board saved.
enum UartMode : uint8_t {
  UART_AC = 0,
};
