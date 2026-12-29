// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// acuart.cpp - serial link to the AC (hardware UART0 variants or software serial).
#include "../../acuart.h"
#include "../../config.h"
#include "../../proto/protocol.h"
#include <SoftwareSerial.h>

static SoftwareSerial *soft = nullptr;
static bool active = false;
static bool useSoft = false;
static const char *lastError = "";
static int8_t softTx = -1, softRx = -1;  // pins held by the software serial, released in acUartEnd()
static LineSettings current;              // line settings of the open UART, valid while active

// SerialConfig is the OR of the UART register fields (cores/esp8266/HardwareSerial.h:35-59,
// cores/esp8266/uart.h:37-52), so every 5..8 / N,E,O / 1,2 combination is one of its values.
static SerialConfig hwConfig(const LineSettings &l) {
  uint8_t c = 0;
  switch (l.data_bits) {
    case 5: c |= UART_NB_BIT_5; break;
    case 6: c |= UART_NB_BIT_6; break;
    case 7: c |= UART_NB_BIT_7; break;
    default: c |= UART_NB_BIT_8; break;
  }
  if (l.parity == 'E') c |= UART_PARITY_EVEN;
  else if (l.parity == 'O') c |= UART_PARITY_ODD;
  else c |= UART_PARITY_NONE;
  c |= (l.stop_bits == 2) ? UART_NB_STOP_BIT_2 : UART_NB_STOP_BIT_1;
  return static_cast<SerialConfig>(c);
}

static EspSoftwareSerial::Config softConfig(const LineSettings &l) {
  // Config values: data bits 5..8 -> +0..+3, parity octal 000/020/030, two stop bits | 0200
  // (libraries/SoftwareSerial/src/SoftwareSerial.h:105-145).
  int v = l.data_bits - 5;
  if (l.parity == 'E') v |= EspSoftwareSerial::PARITY_EVEN;
  else if (l.parity == 'O') v |= EspSoftwareSerial::PARITY_ODD;
  if (l.stop_bits == 2) v |= 0200;
  return static_cast<EspSoftwareSerial::Config>(v);
}

void acUartEnd() {
  if (!active) return;
  if (useSoft) {
    soft->end();
    delete soft;
    soft = nullptr;
    // EspSoftwareSerial end() leaves the TX pin driven (SoftwareSerial.cpp end()); release both pins.
    if (softTx >= 0) pinMode(softTx, INPUT);
    if (softRx >= 0) pinMode(softRx, INPUT);
    softTx = softRx = -1;
  } else {
    Serial.end();
  }
  active = false;
}

// Open the UART with the wiring (mode, pins, inversion) from cfg and the given line settings.
// The port is closed first, so after a failure nothing is left open.
bool acUartOpen(const LineSettings &l) {
  acUartEnd();
  lastError = "";
  if (l.baud < 300 || l.baud > 115200) { lastError = "baud out of range"; return false; }
  if (l.data_bits < 5 || l.data_bits > 8) { lastError = "data bits out of range"; return false; }
  if (l.parity != 'N' && l.parity != 'E' && l.parity != 'O') { lastError = "unknown parity"; return false; }
  if (l.stop_bits != 1 && l.stop_bits != 2) { lastError = "stop bits out of range"; return false; }
  switch (cfg.uart_mode) {
    case UART_HW0:
      useSoft = false;
      Serial.begin(l.baud, hwConfig(l), SERIAL_FULL, 1, cfg.invert != 0);
      break;
    case UART_HW0_TX2:
      useSoft = false;
      Serial.begin(l.baud, hwConfig(l), SERIAL_FULL, 2, cfg.invert != 0);
      break;
    case UART_HW0_SWAP:
      useSoft = false;
      Serial.begin(l.baud, hwConfig(l), SERIAL_FULL, 1, cfg.invert != 0);
      Serial.swap();  // TX GPIO15, RX GPIO13
      break;
    case UART_SOFT:
      if (!pinAllowed(cfg.rx_pin) || cfg.rx_pin == 16) { lastError = "invalid RX pin"; return false; }
      if (cfg.tx_pin != -1 && !pinAllowed(cfg.tx_pin)) { lastError = "invalid TX pin"; return false; }  // -1 = receive only
      if (cfg.rx_pin == cfg.tx_pin) { lastError = "RX and TX must differ"; return false; }
      if ((cfg.led_pin != -1 && (cfg.led_pin == cfg.rx_pin || cfg.led_pin == cfg.tx_pin)) ||
          (cfg.button_pin != -1 && (cfg.button_pin == cfg.rx_pin || cfg.button_pin == cfg.tx_pin))) {
        lastError = "UART pin collides with LED or button pin";
        return false;
      }
      useSoft = true;
      soft = new SoftwareSerial();
      soft->begin(l.baud, softConfig(l), cfg.rx_pin, cfg.tx_pin, cfg.invert != 0, 128);
      softRx = cfg.rx_pin;
      softTx = cfg.tx_pin;
      if (!*soft) {
        delete soft;
        soft = nullptr;
        if (softTx >= 0) pinMode(softTx, INPUT);  // release the pins, as in acUartEnd()
        if (softRx >= 0) pinMode(softRx, INPUT);
        softTx = softRx = -1;
        lastError = "software serial failed to start";
        return false;
      }
      break;
    default:
      lastError = "unknown UART mode";
      return false;
  }
  Serial.setDebugOutput(false);
  current = l;
  active = true;
  return true;
}

bool acUartActive() { return active; }

bool acUartCanSend() { return active && (!useSoft || softTx >= 0); }

int acUartAvailable() {
  if (!active) return 0;
  return useSoft ? soft->available() : Serial.available();
}

int acUartRead() {
  if (!active) return -1;
  return useSoft ? soft->read() : Serial.read();
}

size_t acUartWrite(const uint8_t *buf, size_t len) {
  if (!active) return 0;
  return useSoft ? soft->write(buf, len) : Serial.write(buf, len);
}

void acUartFlush() {
  // Software serial write() returns after the last stop bit, and its flush() would discard the received bytes.
  if (active && !useSoft) Serial.flush();
}

const char *acUartError() { return lastError; }

String acUartDescribe() {
  String s;
  switch (cfg.uart_mode) {
    case UART_HW0: s = F("HW UART0 TX1 RX3"); break;
    case UART_HW0_SWAP: s = F("HW UART0 swapped TX15 RX13"); break;
    case UART_HW0_TX2: s = F("HW UART0 TX2 RX3"); break;
    case UART_SOFT:
      s = "SoftSerial RX" + String(cfg.rx_pin) + (cfg.tx_pin >= 0 ? " TX" + String(cfg.tx_pin) : String(F(" (receive only)")));
      break;
    default: s = F("?"); break;
  }
  // The line settings are those of the protocol module that opened the port.
  if (active) {
    s += ' ';
    s += String(current.baud);
    s += ' ';
    s += String(current.data_bits);
    s += static_cast<char>(current.parity);
    s += String(current.stop_bits);
  }
  if (cfg.invert) s += F(" inverted");
  return s;
}
