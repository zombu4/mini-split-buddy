// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// upload.cpp - AmebaZ2 side of ../../upload.h and of updateRoom() / discardUpdate() (web.h): every upload is refused
// and nothing is written. Updates are made over the serial port (ota_inl.h says why).
#include "../../upload.h"

static String error;

void uploadNew() { error = ""; }
void uploadDeny(const String &why) { error = why; }
void uploadBegin(uint32_t, bool) { error = F("this build takes no update over the network: flash it by serial cable"); }
void uploadData(uint8_t *, size_t) {}
void uploadEnd() {}
void uploadAbort() {}
const String &uploadError() { return error; }
bool uploadTake() { return false; }
void otaStarted(int) {}
void otaProgress(unsigned int, unsigned int) {}
uint32_t updateRoom() { return 0; }
void discardUpdate() {}
