// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// upload.cpp - AmebaZ2 side of ../../upload.h and of updateRoom() / discardUpdate() (web.h): a LibreTiny UF2 file is
// installed into the image slot that is not running (ota_slot.h). The signature that makes the slot bootable is
// written only when the request's handler takes the upload; a failure, an abort, a time-out or a request that never
// reaches its handler leaves the slot without its first sector and restarts the dongle. Every file, a check-only one
// too, has to carry a release statement signed with one of the two keys of release_key.h (ota_slot.h), unless
// "Require signed firmware" has been switched off (../../signing.h): then any image of this chip that fits the slot is
// taken from a user (ota_slot.h). A download by the dongle (online.h) uses the same calls and always has to carry the
// statement, whatever that switch says.
#include <Arduino.h>
#include <libretiny.h>
#include <new>
#include "../../diag.h"
#include "../../online.h"
#include "../../signing.h"
#include "../../upload.h"
#include "boot_guard.h"
#include "ota_slot.h"

// The watchdog is fed for this long. A client that sends so slowly that no buffer fills is ended by the same limit on
// diag.cpp's paused check: nothing here runs between two full buffers.
static const uint32_t UPLOAD_MS = 600000;

typedef ambz2ota::SlotWriter<ambz2guard::Flash> Writer;
static Writer *writer = nullptr;
static String error;
static uint32_t startedAt = 0;
static bool wasCheckOnly = false;
static bool stopped = false;  // the services are stopped for a write: only a restart brings them back
static UploadSource source;
static String note;

static void drop() {
  if (!writer) return;
  writer->abort();
  delete writer;
  writer = nullptr;
}

// The first refusal stays; what was written is taken back at once.
static void refuse(const char *why) {
  if (!error.length()) error = why;
  if (writer) writer->abort();
}

void uploadNew() {
  drop();
  error = "";
  wasCheckOnly = false;
  source = UploadSource();
  note = "";
}

void uploadDeny(const String &why) { error = why; }
void uploadSource(const UploadSource &from) { source = from; }
const char *uploadNote() { return note.length() ? note.c_str() : nullptr; }
const char *releaseAsset() { return "minisplit-buddy-rtl8720cf.uf2"; }
uint32_t releaseRunning() { return ambz2guard::runningRelease(); }
const char *uploadPrepare() { return nullptr; }  // services stop when the slot is about to be written
bool uploadNeedsPreflight() { return true; }

// The switch covers files a user sends. What the dongle downloads is not checked by TLS certificates (design 23.4),
// so its signature is the only check of where it came from.
static bool mustSign() { return source.online || signingRequired(); }

static RelRules rules() {
  RelRules r;
  r.target = REL_TARGET_RTL;
  r.required = mustSign();
  r.online = source.online;
  r.testbuild = source.testbuild;
  r.offerPre = source.offerPre;
  r.running = releaseRunning();
  r.expect = source.expect;
  return r;
}

// Why no file can be taken now, nullptr if one can.
static const char *notNow(const ambz2ota::GuardState &s, bool checkOnly) {
  if (!ambz2ota::knownSlot(s.running)) return "the running image slot is not known: flash by serial cable";
  if (!checkOnly && !s.confirmed)
    return "the running firmware is not confirmed yet: it takes an update after it has run healthy for 10 minutes";
  return nullptr;
}

const char *uploadPreflight(const uint8_t *first, const uint8_t *header, uint32_t size) {
  const ambz2ota::GuardState &s = ambz2guard::state();
  if (const char *why = notNow(s, false)) return why;
  Writer *look = new (std::nothrow) Writer();
  if (!look) return "not enough memory for an update";
  look->begin(ambz2guard::flash(), ambz2guard::keys(), s.running, s.serial, s.rolled, false, rules());
  const char *why = look->write(first, ambz2ota::UF2_BLOCK);  // block 0: nothing is erased for it
  delete look;
  if (why) return why;
  using ambz2ota::le32;
  const uint32_t count = le32(first + 24);
  // The header part's first block: the image's bytes 0..255, with the build's serial number at 0xF4.
  if (count < 17 || size != count * ambz2ota::UF2_BLOCK || le32(header) != 0x0A324655 || le32(header + 20) != count - 16 ||
      le32(header + 12) != 0 || le32(header + 16) != 256)
    return "the file does not have the expected layout";
  const uint32_t serial = le32(header + 32 + ambz2ota::SERIAL_OFFSET);
  if (serial <= s.serial) return "the file is older than the running firmware: build it again";
  if (serial == s.rolled) return "this file was rolled back: build it again";
  return nullptr;
}

// checkOnly: ota_policy::checkOnly(), in the place of the 4 MB build's skipVault.
void uploadBegin(uint32_t, bool checkOnly) {
  if (error.length()) return;
  const ambz2ota::GuardState &s = ambz2guard::state();
  if (const char *why = notNow(s, checkOnly)) {
    error = why;
    return;
  }
  writer = new (std::nothrow) Writer();
  if (!writer) {
    error = F("not enough memory for an update");
    return;
  }
  writer->begin(ambz2guard::flash(), ambz2guard::keys(), s.running, s.serial, s.rolled, checkOnly, rules());
  if (source.testbuild) writer->allowTestBuild();  // the test builds' firmware name too
  if (writer->error()) {
    refuse(writer->error());
    return;
  }
  startedAt = millis();
  if (!checkOnly) {
    stopped = true;
    prepareForFlashWrite();
  }
}

void uploadData(uint8_t *data, size_t len) {
  if (error.length() || !writer) return;
  if (millis() - startedAt >= UPLOAD_MS) {
    refuse("the upload took too long");
    if (flashWriteActive()) diagPause(false);  // the watchdog is no longer fed without progress of loop()
    return;
  }
  lt_wdt_feed();
  delay(1);  // lets the tasks of lower priority run
  if (const char *why = writer->write(data, len)) refuse(why);
}

void uploadEnd() {
  if (error.length() || !writer) return;
  lt_wdt_feed();
  if (const char *why = writer->finish()) refuse(why);
}

void uploadAbort() {
  refuse("the upload broke off");
  drop();
  if (!flashWriteActive()) return;
  scheduleReboot(1000);
  // The restart is scheduled, so uploadLoop() has nothing left to bring back. It would put the restart forward to half
  // a second, and a download's reason, for which online.cpp waits longer, could not be read any more.
  stopped = false;
}

const String &uploadError() { return error; }

bool uploadTake() {
  if (error.length() || !writer || !writer->done()) return false;
  const bool off = !mustSign();
  if (writer->checkOnly()) {
    wasCheckOnly = true;
  } else if (const char *why = writer->sign()) {
    refuse(why);
    return false;
  } else if (off && !writer->replacesRunning() && writer->serial() == ambz2guard::state().rolled) {
    ambz2guard::forgetRolled();  // a rolled-back build installed again is on trial again
  }
  stopped = false;  // the handler restarts the dongle
  if (off && wasCheckOnly)
    note = writer->guarded() ? "not checked for a signature"
                             : "not checked for a signature and not Mini Split Buddy firmware";
  else if (off)
    note = writer->replacesRunning()
               ? "signature checking is off: no signature was checked, and this install does not roll back by itself"
               : "signature checking is off: no signature was checked";
  if (writer->statement().flags & REL_PRERELEASE) note = wasCheckOnly ? "a pre-release" : "a pre-release was installed";
  if (writer->statement().flags & REL_TEST) note = wasCheckOnly ? "a test build" : "a test build was installed";
  delete writer;
  writer = nullptr;
  return true;
}

void otaStarted(int) {}
void otaProgress(unsigned int, unsigned int) {}
uint32_t updateRoom() { return ambz2ota::SLOT_SIZE; }
void discardUpdate() { drop(); }

namespace ambz2guard {
void uploadLoop() {
  // loop() does not run while a request is being read: an upload still held here will never be taken. Nor will the
  // services come back after a request that stopped them and ended without a writer (a denied second file, then a
  // parse failure). A download holds its writer over many passes.
  if (onlineActive() || (!writer && !stopped)) return;
  if (writer) {
    refuse("the upload was not completed");
    drop();
  }
  stopped = false;
  if (flashWriteActive()) scheduleReboot(500);
}

bool uploadWasCheckOnly() { return ::wasCheckOnly; }
}
