// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// acuart.cpp - AmebaZ2 side of ../../acuart.h: the AC link is off. Which pins the dongle wires to the unit is not
// known, so no port is opened and no pin is driven.
#include "../../acuart.h"
#include "../../proto/protocol.h"

static const char *lastError = "";

bool acUartOpen(const LineSettings &) {
  lastError = "the AC link is off in this build";
  return false;
}
void acUartEnd() {}
bool acUartActive() { return false; }
bool acUartCanSend() { return false; }
int acUartAvailable() { return 0; }
int acUartRead() { return -1; }
size_t acUartWrite(const uint8_t *, size_t) { return 0; }
void acUartFlush() {}
const char *acUartError() { return lastError; }
String acUartDescribe() { return F("off"); }
