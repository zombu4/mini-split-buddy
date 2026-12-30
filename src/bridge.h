// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// bridge.h - raw 1:1 TCP <-> UART bridge (one client). Bytes pass unchanged in both directions, with a web login set
// once the client has sent its AUTH line (bridge.cpp).
#pragma once
#include <Arduino.h>

void bridgeBegin();
void bridgeStop();
// Before an update: what the client has sent goes to the unit, the client gets "ERR update" and every connection is
// closed with its memory given back. The server stays and takes clients on the next bridgeLoop() pass.
void bridgeDropForUpdate();
void bridgeLoop();
void bridgeForward(uint8_t b);   // a byte received from the AC (called by every protocol module's receiver)
bool bridgeEnginePaused();       // a client is connected and the running module is told to send nothing
bool bridgeClientConnected();
String bridgeClientIp();
uint32_t bridgeBytesToAc();
uint32_t bridgeBytesFromAc();
uint32_t bridgeBytesDropped();   // bytes of either direction that could not be passed on, since start
