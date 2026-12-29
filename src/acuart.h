// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// acuart.h - the serial link to the AC indoor unit: hardware UART0 (normal, swapped, TX on GPIO2)
// or software serial on any allowed pins, with configurable baud, data bits, parity, stop bits, inversion.
#pragma once
#include <Arduino.h>

struct LineSettings;       // proto/protocol.h

// (re)open the configured wiring (mode, pins, inversion from cfg) with other line settings; false if the
// pin choice is invalid or the settings are unsupported (baud 300..115200, 5..8 data bits, 'N'/'E'/'O', 1 or 2 stop).
bool acUartOpen(const LineSettings &line);
void acUartEnd();
bool acUartActive();
bool acUartCanSend();      // the port is open and has a TX pin (software serial can be receive only, tx_pin = -1)
int acUartAvailable();
int acUartRead();
size_t acUartWrite(const uint8_t *buf, size_t len);
void acUartFlush();        // wait until the transmit buffer is empty; received bytes stay
const char *acUartError(); // why the last acUartOpen() failed, "" if it did not
String acUartDescribe();   // e.g. "HW UART0 TX1 RX3 4800 8E1"

// Pin rules: GPIO 6..11 are the SPI flash pins and are refused. GPIO16 cannot be a software RX pin.
bool pinAllowed(int pin);
