// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of src/hal/esp8266/acuart.cpp: acUartFlush() after a transmission keeps the bytes already received, with software
// serial and with the hardware UART.
// Build and run: sh test/native/run.sh
#include "acuart.h"
#include "config.h"
#include "proto/protocol.h"
#include <SoftwareSerial.h>

uint32_t fake_ms = 0;
EspStub ESP;
Config cfg;

bool pinAllowed(int pin) { return pin >= 0 && pin <= 16 && (pin < 6 || pin > 11); }

static int fails = 0, checks = 0;
static void expect(bool ok, const char *what) { checks++; if (!ok) { fails++; printf("FAIL: %s\n", what); } }

int main() {
  const LineSettings line = {4800, 8, 'E', 1};
  const uint8_t out[2] = {0xBB, 0x00};
  cfg.led_pin = cfg.button_pin = -1;

  cfg.uart_mode = UART_SOFT;
  cfg.rx_pin = 4;
  cfg.tx_pin = 5;
  expect(acUartOpen(line) && SoftwareSerial::last, "software serial open");
  SoftwareSerial::last->rx = {0x11, 0x22};
  acUartWrite(out, sizeof(out));
  acUartFlush();
  expect(acUartAvailable() == 2 && acUartRead() == 0x11 && acUartRead() == 0x22, "software serial: received bytes stay");

  cfg.uart_mode = UART_HW0;
  expect(acUartOpen(line), "hardware UART open");
  Serial.rx = {0x33};
  acUartWrite(out, sizeof(out));
  acUartFlush();
  expect(Serial.flushes == 1 && acUartRead() == 0x33, "hardware UART: waits for the transmitter, bytes stay");

  acUartEnd();
  acUartFlush();
  expect(Serial.flushes == 1, "closed port: nothing to wait for");

  printf("acuart: %d checks, %d failures\n", checks, fails);
  return fails ? 1 : 0;
}
