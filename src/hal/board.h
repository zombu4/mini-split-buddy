// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// board.h - what differs between the boards' pins: which may be used, what they are called, the UART wirings, the
// rules between them and the defaults. No pin is touched here (gpio.h does that).
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include "../config.h"
#include "inline.h"

// The platform also defines two string literals, joined into messages at compile time: HAL_PIN_WORD, which stands before
// a pin's number where a message names it, and HAL_PIN_TAKEN_OVER, which follows such a name when the wiring moves the
// port off that pin (movedOffPin()) and says what takes it.
namespace hal::board {
HAL_INLINE bool pinAllowed(int pin);
HAL_INLINE bool uartModeValid(uint8_t mode);        // one of UartMode
// The names are kept in flash; FromFlash copies one into a string. (A function that returned the pointer would be
// turned into a table in RAM by the compiler.)
template <std::string (*FromFlash)(const char *)> HAL_INLINE std::string pinName(int pin);
// The label of UartMode mode; false past the last one.
template <std::string (*FromFlash)(const char *)> HAL_INLINE bool uartName(size_t mode, std::string &label);
// The pins the wiring of c uses, -1 for none; nullptr, or why c's software serial pins are refused.
HAL_INLINE const char *uartPins(const Config &c, int &rx, int &tx);
HAL_INLINE bool wiringMovesPins(uint8_t uartMode);  // opening this wiring moves the port off the pins it starts on
HAL_INLINE bool movedOffPin(int pin);               // one of those: it cannot then serve the LED or the button
HAL_INLINE const char *buttonPinRefusal(int pin);  // nullptr: the pin may be the button's
HAL_INLINE int8_t usablePin(uint8_t uartMode, int8_t pin);  // the LED or button pin, -1 if it must be left alone
HAL_INLINE const char *unusablePinText();                    // why usablePin() leaves a pin alone
HAL_INLINE void uartDefaults(Config &c);  // wiring and pins of the AC link
HAL_INLINE void pinDefaults(Config &c);   // LED and button
}

#include "board_inl.h"
