// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Stub for the host-side test of src/hal/esp8266/acuart.cpp: SoftwareSerial, and the parts of the core's Serial and pin calls that
// acuart.cpp uses. As in EspSoftwareSerial, flush() empties the receive buffer (SoftwareSerial.cpp, UARTBase::flush).
#pragma once
#include <Arduino.h>
#include <deque>

enum SerialConfig : uint8_t {};
enum : uint8_t {
  UART_NB_BIT_5 = 0x00, UART_NB_BIT_6 = 0x04, UART_NB_BIT_7 = 0x08, UART_NB_BIT_8 = 0x0c,
  UART_PARITY_NONE = 0x00, UART_PARITY_EVEN = 0x02, UART_PARITY_ODD = 0x03,
  UART_NB_STOP_BIT_1 = 0x10, UART_NB_STOP_BIT_2 = 0x30
};
enum { SERIAL_FULL = 0 };
enum { INPUT = 0 };
inline void pinMode(int, int) {}

// The bytes the unit has sent and nobody has read yet, and the number of flush() calls, of either port.
struct PortStub {
  std::deque<uint8_t> rx;
  int flushes = 0;
  int available() { return static_cast<int>(rx.size()); }
  int read() {
    if (rx.empty()) return -1;
    const int b = rx.front();
    rx.pop_front();
    return b;
  }
  size_t write(const uint8_t *, size_t n) { return n; }
};

// Hardware UART: flush() waits for the transmitter and leaves what was received.
struct HardwareSerialStub : PortStub {
  void begin(uint32_t, SerialConfig, int, int, bool) {}
  void end() {}
  void swap() {}
  void setDebugOutput(bool) {}
  void flush() { flushes++; }
};
inline HardwareSerialStub Serial;

namespace EspSoftwareSerial {
enum Config : int {};
enum { PARITY_EVEN = 020, PARITY_ODD = 030 };
}  // namespace EspSoftwareSerial

struct SoftwareSerial : PortStub {
  static inline SoftwareSerial *last = nullptr;
  SoftwareSerial() { last = this; }
  void begin(uint32_t, EspSoftwareSerial::Config, int8_t, int8_t, bool, int) {}
  void end() {}
  explicit operator bool() const { return true; }
  void flush() {
    flushes++;
    rx.clear();
  }
};
