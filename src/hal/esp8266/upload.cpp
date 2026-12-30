// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// upload.cpp - see upload.h.
#include "../../upload.h"
#include <Updater.h>
#include <eboot_command.h>
#include "../../diag.h"
#include "../../imagecheck.h"
#include <umm_malloc/umm_heap_select.h>
#include <ArduinoOTA.h>
#include "../../vault.h"
#include "../../signing.h"
#ifdef ARDUINO_ARCH_ESP8266
#include <ESP8266WebServer.h>
#include "tls_budget.h"
// The heap model counts the web server's upload object and argument array (tls_budget.h).
static_assert(tlsbudget::UPLOAD_CHUNK == HTTP_UPLOAD_BUFLEN, "tls_budget.h counts another upload chunk");
static_assert(sizeof(String) == 12, "tls_budget.h counts the argument array with 12 byte Strings");
static_assert(WEBSERVER_MAX_POST_ARGS * 2 * sizeof(String) + 8 == tlsbudget::POST_ARGS,
              "tls_budget.h counts another argument array");
#endif

static String error;
static bool started = false;  // Update.begin succeeded for this request
static bool staged = false;   // the image is stored, checked and handed to eboot
static bool firstChunk = false;
static uint32_t stagingStart = 0;  // flash address the upload is stored at
static ImageCheck check;
static const char RELEASE_MARK[] = "MSB-ESP4M-VERSION:" FW_VERSION;  // tools/relsign.py reads it from the built file
static_assert(relVersion(FW_VERSION).ok, "FW_VERSION is not a release version (relsig.h)");
static UploadSource source;
static String note;
static bool otaAccepted = false;
static bool mustSign = true;  // this file needs a signature: "Require signed firmware" (signing.h), and every download

uint32_t releaseRunning() { return relVersion(RELEASE_MARK + sizeof("MSB-ESP4M-VERSION:") - 1).number; }
const char *releaseAsset() { return "minisplit-buddy-4m.bin.gz"; }

// Why a signed and whole file is not taken on this path, nullptr if it is.
static const char *releaseRefusal(const RelStatement &s, const UploadSource &from) {
  RelRules rules;
  rules.target = REL_TARGET_ESP4M;
  rules.online = from.online;
  rules.testbuild = from.testbuild;
  rules.offerPre = from.offerPre;
  rules.running = releaseRunning();
  rules.expect = from.expect;
  return relRefusal(s, rules);
}

void uploadSource(const UploadSource &from) {
  source = from;
  // The switch covers files a user sends; a download is signed or refused (TLS does not check certificates).
  if (from.online) mustSign = true;
}
const char *uploadNote() { return note.length() ? note.c_str() : nullptr; }

const char *uploadPrepare() {
  if (!flashWriteActive()) closeConnections();
  if (!flashWriteActive() && !vaultBeforeUpdate())
    return "the settings vault could not be brought up to date; nothing was changed";
  prepareForFlashWrite();
  return nullptr;
}

// The free space behind the running sketch (cores/esp8266/Esp.cpp:623-634) less one sector, in whole sectors: the
// largest size the upload handler asks Update.begin() for, and the limit the update page shows.
uint32_t updateRoom() { return (ESP.getFreeSketchSpace() - 0x1000) & 0xFFFFF000; }

void discardUpdate() {
  // end(false) gives up an unfinished update, but stores the eboot command for one that has all its bytes
  // (Updater.cpp:237), so the command is cleared afterwards in either case.
  if (Update.isRunning()) Update.end(false);
  eboot_command_clear();
}

static void refuse(const String &why) {
  error = why;
  discardUpdate();
}

void uploadNew() {
  error = "";
  started = staged = false;
  source = UploadSource();
  note = "";
  mustSign = signingRequired();
}

void uploadDeny(const String &why) { error = why; }

void uploadBegin(uint32_t contentLength, bool skipVault) {
  discardUpdate();  // an earlier file of the same request
  if (!flashWriteActive()) closeConnections();
  if (!flashWriteActive() && !vaultBeforeUpdate() && !skipVault) {
    error = F("the settings vault could not be brought up to date; to update anyway post to /update?vault=skip");
    return;
  }
  prepareForFlashWrite();
  // The request length (ESP8266WebServer.h:77) is a little more than the file. Reserving that much instead of all
  // the free space stores the upload as high as possible, which leaves eboot the most room to unpack a gzip image.
  uint32_t size = updateRoom();
  if (contentLength && contentLength < size) size = contentLength;
  // The signed 4 MB build has a second heap in IRAM. For a file a user sends it is idle here, and Updater takes its
  // buffer from it (core Updater.cpp, begin). A download keeps it for its connections (upload.h,
  // updaterInSecondHeap). Without a second heap the guard does nothing (umm_heap_select.h).
  bool second = true;
  second = updaterInSecondHeap(source);
  bool begun;
  if (second) {
    HeapSelectIram iram;
    begun = Update.begin(size, U_FLASH);
  } else {
    begun = Update.begin(size, U_FLASH);
  }
  if (!begun) {
    error = "begin failed: " + Update.getErrorString();
    return;
  }
  stagingStart = imageStagingStart(size);
  check.begin(mustSign);
  started = firstChunk = true;
}

void uploadData(uint8_t *data, size_t len) {
  if (!started || error.length()) return;
  if (firstChunk) {
    firstChunk = false;
    // Anything that is not firmware this build takes is refused before it is written.
    const char *why = imageHeaderError(data, len, ESP.getFlashChipRealSize(), ESP.getFlashChipMode(), !mustSign);
    // A raw image carries no signature.
    if (!why && mustSign && data[0] != 0x1f) why = "only a signed .bin.gz of a release is installed";
    if (why) {
      refuse(why);
      return;
    }
  }
  check.add(data, len);
  if (Update.write(data, len) != len) refuse("write failed: " + Update.getErrorString());
  diagHeapSample();
}

void uploadEnd() {
  if (!started || error.length()) return;
  // What was received, before Update.end hands anything to eboot.
  if (const char *why = check.finish(stagingStart)) {
    refuse(why);
    return;
  }
  // Before Update.end() can write a command for eboot.
  if (!mustSign) {
    note = "signature checking is off: no signature was checked";
  } else {
    if (const char *why = releaseRefusal(check.statement(), source)) {
      refuse(why);
      return;
    }
    if (check.statement().flags & REL_PRERELEASE) note = "a pre-release was installed";
    if (check.statement().flags & REL_TEST) note = "a test build was installed";
  }
  diagHeapSample();
  if (!Update.end(true)) {
    refuse("verify failed: " + Update.getErrorString());
    return;
  }
  // What is now in flash. The last part is written by end(), so this runs after it; the command for eboot is held
  // back until the stored image has passed.
  const int mode = check.gzip() ? -1 : check.modeByte();
  if (const char *why = imageCheckHeldBack(stagingStart, check.length(), mode, ESP.getFlashChipRealSize(),
                                           ESP.getFlashChipMode()
                                           , mustSign
                                           )) {
    refuse(String(F("stored image: ")) + why);
    return;
  }
  staged = true;
}

void uploadAbort() {
  if (started) refuse(F("upload aborted"));
  // The done handler does not run after an abort; restore the stopped services. The stall watchdog, paused for the
  // write, watches again until the restart.
  if (flashWriteActive()) {
    diagPause(false);
    scheduleReboot(2000);
  }
}

const String &uploadError() { return error; }

bool uploadTake() {
  const bool was = staged;
  staged = started = false;
  return was;
}

void otaStarted(int command) {
  otaAccepted = false;
  mustSign = signingRequired();
  prepareForFlashWrite();
  // ArduinoOTA also takes filesystem images (ArduinoOTA.cpp:175-176). One would be written from the start of the
  // filesystem area, whose last sector holds settings copy B (config.cpp), and nothing here reads a filesystem.
  // onStart runs after Update.begin and before the first byte is received (ArduinoOTA.cpp:245-313); ending the
  // update here resets the Updater (Updater.cpp:222-231), so nothing is written and the error path reboots.
  if (command == U_FS) Update.end(false);
  // No firmware over settings the vault does not hold; POST /update?vault=skip overrides.
  else if (!vaultBeforeUpdate()) Update.end(false);
}

// A gzip image is checked like a web upload once all of it is stored (ArduinoOTA.cpp: progress is reported after
// the last write, before Update.end). A raw image has the MD5 that ArduinoOTA gives Updater (ArduinoOTA.cpp:267).
void otaProgress(unsigned int done, unsigned int total) {
  if (done != total || !Update.isRunning() || !Update.isFinished()) return;
  const uint32_t start = imageStagingStart(total);
  // Only a signed release that this path takes: ArduinoOTA has no ?testbuild=1. Anything else is discarded before
  // Update.end().
  if (mustSign) {
    RelStatement statement;
    if (!imageStagedIsGzip(start) ||
        imageCheckStaged(start, total, -1, ESP.getFlashChipRealSize(), ESP.getFlashChipMode(), &statement) ||
        releaseRefusal(statement, UploadSource()))
      discardUpdate();
    else
      otaAccepted = true;
    return;
  }
  // "Require signed firmware" is off: any firmware for this chip.
  otaAccepted = true;
  if (!imageStagedIsGzip(start)) {
    // Updater has written the chip's flash mode over byte 2 of a raw image, and the core's CRC is of the byte as built,
    // which is one of the four modes.
    for (int mode = 0; mode < 4; mode++)
      if (!imageCheckStaged(start, total, mode, ESP.getFlashChipRealSize(), ESP.getFlashChipMode(), nullptr, false))
        return;
    discardUpdate();
    return;
  }
  // Once discarded, ArduinoOTA's own Update.end() fails and it reports an error.
  if (imageCheckStaged(start, total, -1, ESP.getFlashChipRealSize(), ESP.getFlashChipMode(), nullptr, false))
    discardUpdate();
}
void otaEnded() {
  if (!otaAccepted) eboot_command_clear();
}
