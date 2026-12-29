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

#ifdef MSB_ONLINE_UPDATE
// The signed builds. Who sends the file, after uploadNew(), which stands for a manual upload without ?testbuild=1.
struct UploadSource {
  bool online = false;     // the dongle downloads it (online.h)
  bool testbuild = false;  // ?testbuild=1
  bool offerPre = false;   // "Offer pre-releases"
  uint32_t expect = 0;     // online: the number of the release tag
};
void uploadSource(const UploadSource &from);
const char *uploadNote();    // for the answer after uploadTake(): what was installed, or nullptr
const char *releaseAsset();  // the release file of this kind of dongle
uint32_t releaseRunning();   // the number of the running release (relsig.h)
// Before a download: stops what an update stops, where that has to happen before the connection is made (ESP8266,
// with uploadBegin's vault rule). Why not, or nullptr.
const char *uploadPrepare();
// True if a download is looked at before anything is erased (RTL8720CF): uploadPreflight() then takes the first 512
// bytes of the file, the 512 byte block that starts the header part (block count - 16) and the file's size.
bool uploadNeedsPreflight();
const char *uploadPreflight(const uint8_t *first, const uint8_t *header, uint32_t size);
#endif

#ifndef MSB_TRANSITION
// ArduinoOTA's onStart and onProgress.
void otaStarted(int command);
void otaProgress(unsigned int done, unsigned int total);
#ifdef MSB_ONLINE_UPDATE
void otaEnded();  // ArduinoOTA's onEnd: an image otaProgress() did not accept is not installed
#endif
#endif
