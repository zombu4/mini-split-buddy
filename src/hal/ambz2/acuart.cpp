// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// acuart.cpp - AmebaZ2 side of ../../acuart.h: the AC link on UART0, RX PA13 and TX PA14 (board_types.h), through
// LibreTiny's Serial0 (cores/realtek-ambz2/arduino/libraries/Serial/Serial.cpp). The log stays on UART2.
#include <Arduino.h>
#include "../../acuart.h"
#include "../../config.h"
#include "../../proto/protocol.h"
#include "../board.h"

static const char *lastError = "";
static bool active = false;
static LineSettings current;  // line settings of the open UART, valid while active

void acUartEnd() {
  if (!active) return;
  Serial0.end();
  active = false;
}

// LibreTiny sets 7 or 8 data bits; the port cannot invert its lines.
bool acUartOpen(const LineSettings &l) {
  acUartEnd();
  lastError = "";
  if (l.baud < 300 || l.baud > 115200) { lastError = "baud out of range"; return false; }
  if (l.data_bits != 7 && l.data_bits != 8) { lastError = "data bits out of range"; return false; }
  if (l.parity != 'N' && l.parity != 'E' && l.parity != 'O') { lastError = "unknown parity"; return false; }
  if (l.stop_bits != 1 && l.stop_bits != 2) { lastError = "stop bits out of range"; return false; }
  if (cfg.invert) { lastError = "this board cannot invert the AC link"; return false; }
  uint16_t config = l.data_bits == 7 ? SERIAL_DATA_7 : SERIAL_DATA_8;
  config |= l.parity == 'E' ? SERIAL_PARITY_EVEN : l.parity == 'O' ? SERIAL_PARITY_ODD : SERIAL_PARITY_NONE;
  config |= l.stop_bits == 2 ? SERIAL_STOP_BIT_2 : SERIAL_STOP_BIT_1;
  Serial0.begin(l.baud, config, hal::board::AC_RX_PIN, hal::board::AC_TX_PIN);
  if (!Serial0) { lastError = "the serial port did not open"; return false; }
  current = l;
  active = true;
  return true;
}

bool acUartActive() { return active; }
bool acUartCanSend() { return active; }
int acUartAvailable() { return active ? Serial0.available() : 0; }
int acUartRead() { return active ? Serial0.read() : -1; }

size_t acUartWrite(const uint8_t *buf, size_t len) { return active ? Serial0.write(buf, len) : 0; }

void acUartFlush() {
  if (active) Serial0.flush();
}

const char *acUartError() { return lastError; }

String acUartDescribe() {
  String s = F("HW UART0 RX PA13 TX PA14");
  if (active) {
    s += ' ';
    s += String(current.baud);
    s += ' ';
    s += String(current.data_bits);
    s += static_cast<char>(current.parity);
    s += String(current.stop_bits);
  }
  return s;
}
