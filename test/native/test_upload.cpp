// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of upload.cpp (what POST /update and ArduinoOTA install) and boot.cpp of the regular build and, with
// MSB_LAYOUT_4M, of the 4 MB build. Use: test_upload <1 MB raw> <1 MB gzip> <4 MB gzip>
#include <ArduinoOTA.h>
#include <Updater.h>
#include "boot.h"
#include "upload.h"
#include "vault_test.h"

uint32_t fake_ms = 1000;
EspStub ESP;
BootMode gBootMode = BOOT_NORMAL;

static bool flashing = false;
static int reboots = 0;
void scheduleReboot(uint32_t) { reboots++; }
void prepareForFlashWrite() {
  flashing = true;
  configHoldWrites(true);
}
bool flashWriteActive() { return flashing; }

#ifdef MSB_LAYOUT_4M
static const uint32_t CHIP_SEEN = 0x400000;
#else
static const uint32_t CHIP_SEEN = 0x100000;
#endif

static void freshChip() {
  blank();
  flashchip->chip_size = fakeFlash.headerSize = CHIP_SEEN;
  flashing = false;
  configHoldWrites(false);
  eboot_command_clear();
  Update = UpdaterClass();
}

static bool staged() {
  eboot_command cmd;
  return eboot_command_read(&cmd) == 0;
}

// The upload handler's calls for one file.
static void send(Bytes file, bool skipVault = false) {
  uploadNew();
  uploadBegin(file.size() + 200, skipVault);
  for (size_t i = 0; i < file.size(); i += 2048)
    uploadData(&file[i], file.size() - i < 2048 ? file.size() - i : 2048);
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
#ifdef MSB_LAYOUT_4M
  expect(taken(gz4), "the 4 MB gzip file");
#else
  expect(!taken(gz4), "the regular firmware refuses the 4 MB gzip file");
#endif
  expect(!taken(cut), "a file cut short");

  // A request that may not upload leaves a checked image staged.
  freshChip();
  send(gz);
  uploadNew();
  uploadDeny("not authorized");
  uploadData(raw4.data(), 100);
  uploadEnd();
  expect(staged() && !strcmp(uploadError().c_str(), "not authorized"), "denied request changes nothing");

  freshChip();
  uploadNew();
  uploadBegin(gz.size(), false);
  reboots = 0;
  uploadAbort();
  expect(!staged() && reboots == 1 && !Update.isRunning(), "aborted upload");

  freshChip();
  expect(ota(raw) && (freshChip(), ota(gz)), "ArduinoOTA takes raw and gzip");
  freshChip();
  expect(!ota(cut) && !staged(), "ArduinoOTA drops a damaged gzip file");
  freshChip();
  expect(!ota(gz, U_FS) && !staged(), "ArduinoOTA filesystem images are ended before the first byte");

#ifdef MSB_LAYOUT_4M
  // Settings the vault does not hold.
  freshChip();
  put(NEW_A, settings("home"), 1);
  fakeFlash.eraseFailSector = SLOT_A / 4096;
  send(gz4);
  expect(!uploadTake() && !staged() && !flashing && uploadError().length(), "vault behind: refused, nothing stopped");
  send(gz4, true);
  expect(uploadTake() && staged(), "unless skipped");
  freshChip();
  put(NEW_A, settings("home"), 1);
  fakeFlash.eraseFailSector = SLOT_A / 4096;
  expect(!ota(gz4) && !staged(), "ArduinoOTA: refused while the vault is behind");
  freshChip();
  put(NEW_A, settings("home"), 1);
  expect(ota(gz4) && vaultHas("home"), "ArduinoOTA: the vault is brought up to date first");
#else
  // Boot: the stored settings, or the compiled ones for this run only.
  freshChip();
  put(OLD_A, settings("home"), 1);
  expect(bootSettings(BOOT_NORMAL) == BOOT_NORMAL && !strcmp(cfg.wifi_ssid, "home"), "boot reads the settings");
  int writes = fakeFlash.writes;
  Config d;
  configDefaults(d);
  expect(bootSettings(BOOT_SAFE_DEFAULTS) == BOOT_SAFE_DEFAULTS && !strcmp(cfg.wifi_ssid, d.wifi_ssid) &&
             fakeFlash.writes == writes, "safe defaults: not saved");

  // Factory reset after a stay in the 4 MB layout: nothing with a password stays above 1 MB.
  freshChip();
  put(OLD_A, settings("home"), 1);
  put(NEW_A, settings("four"), 5);
  put(NEW_B, settings("four2"), 6);
  put(SLOT_A, settings("slot"), 1);
  put(SLOT_B, settings("torn"), 1);
  memset(at(SLOT_B), 0xFF, 4);  // a torn vault write: the magic is written last
  bootSettings(BOOT_NORMAL);
  expect(factoryReset(), "factory reset");
  for (uint32_t s : {NEW_A, NEW_B, SLOT_A, SLOT_B})
    expect(sector(s) == Bytes(4096, 0xFF), "erased above 1 MB");
  Config stored;
  expect(configReadStored(stored) && !strcmp(stored.wifi_ssid, d.wifi_ssid) && flashchip->chip_size == 0x100000,
         "defaults below it");
  freshChip();
  put(OLD_A, settings("home"), 1);
  put(NEW_A, settings("four"), 5);
  fakeFlash.eraseFailSector = NEW_A / 4096;
  expect(!factoryReset(), "a sector that stays is reported");
  freshChip();
  put(OLD_A, settings("home"), 1);
  fakeFlash.realSize = 0x100000;
  expect(factoryReset() && untouched(0x100000, 0x400000), "1 MB chip: nothing above is touched");
  freshChip();
  put(OLD_A, settings("home"), 1);
  writes = fakeFlash.erases;
  expect(factoryReset() && untouched(0x100000, 0x400000), "blank above 1 MB: nothing erased there");
#endif

#ifdef MSB_LAYOUT_4M
  printf("upload, 4 MB build: %d checks, %d failed\n", checks, fails);
#else
  printf("upload and boot, regular build: %d checks, %d failed\n", checks, fails);
#endif
  return fails ? 1 : 0;
}
