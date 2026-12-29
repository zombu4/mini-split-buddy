// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// AmebaZ2 side of ../board.h. A pin number is the number of the PA pad, which is also the LibreTiny pin number
// (boards/variants/generic-rtl8720cf-2mb-896k.h, PIN_PAxx).
#pragma once
#include <Arduino.h>

// Messages (../board.h).
#define HAL_PIN_WORD "PA"
#define HAL_PIN_TAKEN_OVER " is taken over by the UART"

namespace hal::board {
// Offered for the LED and the button: the pads of the variant that are neither a data line of UART0 (PA11 to PA14) or
// UART1 (PA00 to PA03), either of which may be wired to the AC unit, nor flash (PA07 to PA12), nor the flash and log
// port UART2 (PA15, PA16). PA00 is also the download mode strap.
HAL_INLINE bool pinAllowed(int pin) { return pin == 4 || (pin >= 17 && pin <= 20) || pin == 23; }

HAL_INLINE bool uartModeValid(uint8_t mode) { return mode == UART_AC; }

static const int8_t AC_RX_PIN = 13, AC_TX_PIN = 14;

// The pins a pin field offers: -1 (none) and every pin pinAllowed() takes.
static const int8_t PIN_CHOICES[] = {-1, 4, 17, 18, 19, 20, 23};

template <std::string (*FromFlash)(PGM_P)> HAL_INLINE std::string pinName(int pin) {
  if (pin == -1) return FromFlash(PSTR("none"));
  return (pin < 10 ? "PA0" : "PA") + std::to_string(pin);
}

template <std::string (*FromFlash)(PGM_P)> HAL_INLINE bool uartName(size_t mode, std::string &label) {
  if (mode != UART_AC) return false;
  label = FromFlash(PSTR("UART0: RX PA13, TX PA14"));
  return true;
}

HAL_INLINE const char *uartPins(const Config &, int &rx, int &tx) {
  rx = AC_RX_PIN;
  tx = AC_TX_PIN;
  return nullptr;
}

HAL_INLINE bool wiringMovesPins(uint8_t) { return false; }
HAL_INLINE bool movedOffPin(int) { return false; }
HAL_INLINE const char *buttonPinRefusal(int) { return nullptr; }
// A pin number from a stored record that is not offered is left alone.
HAL_INLINE int8_t usablePin(uint8_t, int8_t pin) { return pinAllowed(pin) ? pin : -1; }
HAL_INLINE const char *unusablePinText() { return " ignored: not a pin this build drives"; }

HAL_INLINE void uartDefaults(Config &c) {
  c.uart_mode = UART_AC;
  c.rx_pin = -1;
  c.tx_pin = -1;
}

HAL_INLINE void pinDefaults(Config &c) {
  c.led_pin = -1;  // the dongle's LED and button pins are not known
  c.led_inverted = 0;
  c.button_pin = -1;
}
}
