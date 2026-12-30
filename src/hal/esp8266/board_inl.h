// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ESP8266 side of ../board.h.
#pragma once
#include <Arduino.h>

// Messages (../board.h).
#define HAL_PIN_WORD "GPIO"
#define HAL_PIN_TAKEN_OVER " is taken over by the swapped UART"

namespace hal::board {
// ArduinoOTA runs (ota_inl.h), and takes its password only before it starts.
static const bool HAS_ARDUINO_OTA = true;
// Pin rules: GPIO 6..11 are the SPI flash pins.
HAL_INLINE bool pinAllowed(int pin) {
  if (pin < 0 || pin > 16) return false;
  if (pin >= 6 && pin <= 11) return false;
  return true;
}

HAL_INLINE bool uartModeValid(uint8_t mode) { return mode <= UART_SOFT; }

// The pins a pin field offers: -1 (none) and every GPIO pinAllowed() takes.
static const int8_t PIN_CHOICES[] = {-1, 0, 1, 2, 3, 4, 5, 12, 13, 14, 15, 16};

template <std::string (*FromFlash)(PGM_P)> HAL_INLINE std::string pinName(int pin) {
  switch (pin) {
    case -1: return FromFlash(PSTR("none"));
    case 0: return FromFlash(PSTR("GPIO0 (boot strap: must be high at boot)"));
    case 1: return FromFlash(PSTR("GPIO1 (UART0 TX)"));
    case 2: return FromFlash(PSTR("GPIO2 (boot strap: must be high at boot)"));
    case 3: return FromFlash(PSTR("GPIO3 (UART0 RX)"));
    case 15: return FromFlash(PSTR("GPIO15 (boot strap: must be low at boot)"));
    case 16: return FromFlash(PSTR("GPIO16 (no interrupts: not for soft RX)"));
    default: return "GPIO" + std::to_string(pin);
  }
}

template <std::string (*FromFlash)(PGM_P)> HAL_INLINE bool uartName(size_t mode, std::string &label) {
  switch (mode) {
    // Short enough for a select box on a phone: the hardware UART0 and its two other pin sets.
    case UART_HW0: label = FromFlash(PSTR("UART0: TX GPIO1, RX GPIO3")); return true;
    case UART_HW0_SWAP: label = FromFlash(PSTR("Swapped: TX GPIO15, RX GPIO13")); return true;
    case UART_HW0_TX2: label = FromFlash(PSTR("UART0: TX GPIO2, RX GPIO3")); return true;
    case UART_SOFT: label = FromFlash(PSTR("Software serial on the pins below")); return true;
    default: return false;
  }
}

HAL_INLINE const char *uartPins(const Config &c, int &rx, int &tx) {
  switch (c.uart_mode) {
    case UART_HW0: tx = 1; rx = 3; break;
    case UART_HW0_SWAP: tx = 15; rx = 13; break;
    case UART_HW0_TX2: tx = 2; rx = 3; break;
    case UART_SOFT:
      tx = c.tx_pin; rx = c.rx_pin;
      if (!pinAllowed(rx) || rx == 16) return "software serial RX pin not allowed (GPIO16 has no interrupt)";
      if (tx != -1 && !pinAllowed(tx)) return "software serial TX pin not allowed";
      if (rx == tx) return "RX and TX pins must differ";
      break;
  }
  return nullptr;
}

// The swapped UART starts on GPIO1 / GPIO3 and then moves: the core sets both to inputs (cores/esp8266/uart.cpp
// uart_swap, :773-788), also when the port is opened again after the LED or button claimed them.
HAL_INLINE bool wiringMovesPins(uint8_t uartMode) { return uartMode == UART_HW0_SWAP; }
HAL_INLINE bool movedOffPin(int pin) { return pin == 1 || pin == 3; }

HAL_INLINE const char *buttonPinRefusal(int pin) {
  return pin == 15 ? "GPIO15 cannot be the button pin (held low at boot, would read as pressed)" : nullptr;
}

HAL_INLINE int8_t usablePin(uint8_t uartMode, int8_t pin) {
  return wiringMovesPins(uartMode) && movedOffPin(pin) ? -1 : pin;
}

HAL_INLINE const char *unusablePinText() { return " ignored: the swapped UART takes over GPIO1 and GPIO3"; }

HAL_INLINE void uartDefaults(Config &c) {
  c.uart_mode = UART_HW0;
  c.rx_pin = 3;
  c.tx_pin = 1;
}

HAL_INLINE void pinDefaults(Config &c) {
  c.led_pin = 2;   // ESP-12F module LED, active low: confirmed on the test unit 2026-12-26 (steady on with GPIO2 low)
  c.led_inverted = 1;
  c.button_pin = -1;
}
}
