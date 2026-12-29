// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// upload.h - what decides whether an uploaded firmware file is installed, for POST /update of all builds and for
// ArduinoOTA of the regular and 4 MB ones. updateRoom() and discardUpdate() of web.h are here too. The transition
// firmware takes what transition/policy.h allows; the others what imagecheck.h accepts.
#pragma once
#include <Arduino.h>
#include "web.h"

// In the order of the upload handler's calls. uploadNew() at the start of a file; uploadDeny() for a request that may
// not upload, which leaves whatever is stored alone.
void uploadNew();
void uploadDeny(const String &why);
// Stops what writes flash and begins the update. 4 MB build: refused while the vault cannot be brought up to date,
// unless skipVault.
void uploadBegin(uint32_t contentLength, bool skipVault);
void uploadData(uint8_t *data, size_t len);
void uploadEnd();    // checks what was received and what is in flash; only then is eboot told to install it
void uploadAbort();  // schedules the restart if services were stopped
const String &uploadError();  // why the file was refused; empty if it was not
// For the handler that answers the request: true if a checked image is waiting for the restart.
bool uploadTake();

#ifndef MSB_TRANSITION
// ArduinoOTA's onStart and onProgress.
void otaStarted(int command);
void otaProgress(unsigned int done, unsigned int total);
#endif
