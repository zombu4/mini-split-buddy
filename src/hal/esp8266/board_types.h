// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ESP8266 types of ../uart_mode.h.
#pragma once
#include <cstdint>

// UART wiring choices for the link to the AC indoor unit.
enum UartMode : uint8_t {
  UART_HW0 = 0,       // hardware UART0, TX GPIO1, RX GPIO3
  UART_HW0_SWAP = 1,  // hardware UART0 swapped, TX GPIO15, RX GPIO13
  UART_HW0_TX2 = 2,   // hardware UART0, TX GPIO2, RX GPIO3
  UART_SOFT = 3,      // software serial on configurable pins
};
