// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of upload.cpp (what POST /update and ArduinoOTA install) and boot.cpp. The uploads here are unsigned
// files and run with "Require signed firmware" switched off, unless a case says that it is on; signed files are
// test_signed_esp.cpp's. Use: test_upload <1 MB raw> <1 MB gzip> <4 MB gzip>
#include <ArduinoOTA.h>
#include <Updater.h>
#include "boot.h"
#include "diag.h"
#include "onlineprefs.h"
#include "upload.h"
#include "vault_test.h"

uint32_t fake_ms = 1000;
EspStub ESP;
BootMode gBootMode = BOOT_NORMAL;

static bool flashing = false;
static int reboots = 0;
static bool watchdogPaused = false;
static int heapSamples = 0;
void diagPause(bool paused) { watchdogPaused = paused; }
void diagHeapSample() { heapSamples++; }
void scheduleReboot(uint32_t) { reboots++; }
void prepareForFlashWrite() {
  flashing = true;
  configHoldWrites(true);
  diagPause(true);
}
bool flashWriteActive() { return flashing; }
static int closedBeforeWrite = 0;  // closeConnections() before prepareForFlashWrite()
void closeConnections() {
  if (!flashing) closedBeforeWrite++;
}

static const uint32_t CHIP_SEEN = 0x400000;

// A blank chip with "Require signed firmware" switched off, or left on with required.
static void freshChip(bool required = false) {
  blank();
  flashchip->chip_size = fakeFlash.headerSize = CHIP_SEEN;
  flashing = false;
  configHoldWrites(false);
  if (!required) {
    OnlinePrefs p;
    p.unsignedAllowed = true;
    expect(onlinePrefsSave(p), "the switch is off");
  }
  eboot_command_clear();
  Update = UpdaterClass();
}

static bool staged() {
  eboot_command cmd;
  return eboot_command_read(&cmd) == 0;
}

// The upload handler's calls for one file, in the pieces of HTTP_UPLOAD_BUFLEN (platformio.ini).
static void send(Bytes file, bool skipVault = false) {
  uploadNew();
  uploadBegin(file.size() + 200, skipVault);
  for (size_t i = 0; i < file.size(); i += 1024)
    uploadData(&file[i], file.size() - i < 1024 ? file.size() - i : 1024);
  uploadEnd();
}

static bool taken(const Bytes &file) {
  freshChip();
  send(file);
  const bool command = staged();
  const bool take = uploadTake();
  expect(command == take && take == !uploadError().length(), "a command for eboot exactly for a file that is taken");
  return take;
}

// ArduinoOTA.cpp: Update.begin, onStart, the data, onProgress; true if the image would be installed.
static bool ota(Bytes file, int command = U_FLASH) {
  Update.begin(file.size(), U_FLASH);
  ArduinoOTA.command = command;
  otaStarted(ArduinoOTA.getCommand());
  if (!Update.isRunning()) return false;
  Update.write(file.data(), file.size());
  otaProgress(file.size(), file.size());
  return Update.end() && staged();
}

int main(int argc, char **argv) {
  if (argc != 4) return 2;
  const Bytes raw = load(argv[1]), gz = load(argv[2]), gz4 = load(argv[3]);
  Bytes raw4 = raw, cut(gz.begin(), gz.end() - 10);
  raw4[3] = 0x40;

  expect(taken(raw) && taken(gz), "this layout's firmware, raw and gzip");
  expect(taken(gz4), "the 4 MB gzip file");
  expect(!taken(cut), "a file cut short");

  // With the switch on, neither path takes an unsigned file.
  freshChip(true);
  send(gz4);
  expect(!uploadTake() && !staged() && uploadError().length(), "switch on: an unsigned upload is refused");
  freshChip(true);
  expect(!ota(raw) && !staged(), "switch on: ArduinoOTA drops an unsigned raw image");
  freshChip(true);
  expect(!ota(gz4) && !staged(), "switch on: ArduinoOTA drops an unsigned gzip file");

  // A request that may not upload leaves a checked image staged.
  freshChip();
  send(gz);
  uploadNew();
  uploadDeny("not authorized");
  uploadData(raw4.data(), 100);
  uploadEnd();
  expect(staged() && !strcmp(uploadError().c_str(), "not authorized"), "denied request changes nothing");

  // Updater's buffer is taken with the second heap selected; the selection ends with begin(). With a vault to save,
  // connections are closed first.
  freshChip();
  closedBeforeWrite = 0;
  send(gz);
  expect(Update.beganInIram && !fakeIramSelected, "Updater begins in the second heap, which is deselected after");
  expect(closedBeforeWrite == 1, "streams and bridge closed before the vault save");

  freshChip();
  uploadNew();
  uploadBegin(gz.size(), false);
  reboots = 0;
  uploadAbort();
  expect(!staged() && reboots == 1 && !Update.isRunning(), "aborted upload");
  expect(!watchdogPaused, "the stall watchdog watches again after an abort");

  // The connection drops after the file's end and before the form's end: the handler is told to abort.
  freshChip();
  heapSamples = 0;
  send(gz);
  expect(staged() && heapSamples > 0, "a finished file is staged, its heap minima sampled");
  reboots = 0;
  uploadAbort();
  expect(!staged() && reboots == 1 && !watchdogPaused, "an abort after the finished file discards it and restarts");

  freshChip();
  expect(ota(raw) && (freshChip(), ota(gz)), "ArduinoOTA takes raw and gzip");
  freshChip();
  expect(!ota(cut) && !staged(), "ArduinoOTA drops a damaged gzip file");
  freshChip();
  expect(!ota(gz, U_FS) && !staged(), "ArduinoOTA filesystem images are ended before the first byte");

  // Settings the vault does not hold.
  freshChip();
  put(NEW_A, settings("home"), 1);
  fakeFlash.eraseFailSector = SLOT_A / 4096;
  closedBeforeWrite = 0;
  send(gz4);
  expect(closedBeforeWrite == 1, "closed also where the vault then refuses");
  expect(!uploadTake() && !staged() && !flashing && uploadError().length(), "vault behind: refused, nothing stopped");
  send(gz4, true);
  expect(uploadTake() && staged(), "unless skipped");
  freshChip();
  put(NEW_A, settings("home"), 1);
  fakeFlash.eraseFailSector = SLOT_A / 4096;
  expect(!ota(gz4) && !staged(), "ArduinoOTA: refused while the vault is behind");
  freshChip();
  put(NEW_A, settings("home"), 1);
  expect(ota(gz4) && vaultHas("home") && vaultState() == VAULT_OK, "ArduinoOTA: the vault is brought up to date first");

  // Boot: the stored settings, or the compiled ones for this run only.
  freshChip();
  put(NEW_A, settings("home"), 1);
  expect(bootSettings(BOOT_NORMAL) == BOOT_NORMAL && !strcmp(cfg.wifi_ssid, "home") && vaultState() == VAULT_OK,
         "boot reads the settings");
  const int writes = fakeFlash.writes;
  Config d;
  configDefaults(d);
  expect(bootSettings(BOOT_SAFE_DEFAULTS) == BOOT_SAFE_DEFAULTS && !strcmp(cfg.wifi_ssid, d.wifi_ssid) &&
             fakeFlash.writes == writes, "safe defaults: not saved");

  // A factory reset behind an install or an upload, which hold the settings writes: the hold is put back to the boot's.
  Config erasedTo;
  freshChip();
  put(NEW_A, settings("home"), 1);
  configHoldWrites(true);
  expect(factoryReset() && configReadStored(erasedTo) && !erasedTo.wifi_ssid[0] && !erasedTo.web_pass[0],
         "writes held: the reset writes the defaults");
  freshChip();
  put(NEW_A, settings("home"), 1);
  fakeFlash.realSize = 0x100000;  // a chip this image was not built for stays held
  expect(!factoryReset() && configReadStored(erasedTo) && !strcmp(erasedTo.wifi_ssid, "home"),
         "another chip: the reset is refused and the record stays");
  fakeFlash.realSize = CHIP_SEEN;
  configHoldWrites(false);

  printf("upload and boot: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
