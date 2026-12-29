// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// boot_guard.h - the boot guard and the automatic keep of the RTL8720CF (rules: guard_rules.h), and what the upload
// (upload.cpp) and the rest of the hardware layer ask of them. The guard itself runs in lt_init_variant(), before the
// static constructors and setup(), and arms the hardware watchdog there.
#pragma once
#include <string>
#include "guard_rules.h"

namespace ambz2guard {
// The flash chip through the SDK's flash calls (flash_api.h), which work before LibreTiny's partition layer is set up.
// erase() and write() take only the guard's sectors and the slot that is not running; write() also takes the four
// bytes with the running image's type.
struct Flash {
  bool read(uint32_t at, uint8_t *to, uint32_t n);
  bool erase(uint32_t at);
  bool write(uint32_t at, const uint8_t *from, uint32_t n);
  void feed();
};
Flash &flash();
const ambz2ota::Keys &keys();
const ambz2ota::GuardState &state();  // of this run
uint32_t runningRelease();            // the number of this image's version (../../relsig.h)

void forgetRolled();  // drops the note of the rolled-back build: that build is on trial again when it starts
bool locked();    // on trial: settings are not written
void liftLock();  // the factory reset button: someone is at the dongle
void bootStep();  // between the steps of setup(): feeds the watchdog
void loopStep();  // end of every loop() pass: keep, restart of a trial, abandoned uploads
void appendInfo(std::string &json);  // the "update" member of /api/v1/info

// upload.cpp
void uploadLoop();         // a loop() pass with an upload still held: it was never taken
bool uploadWasCheckOnly();  // the upload that uploadTake() took wrote nothing
}

bool diagHttpSeen();  // diag.cpp: a request has reached the web server
