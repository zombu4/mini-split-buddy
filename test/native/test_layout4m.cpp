// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of the settings on the flash of a dongle moved from the 1 MB layout: config.cpp and vault.cpp.
// Use: test_layout4m <flash image written by the transition suite of release v2.1.0> <out: flash after saves here>
//                    <out: flash after a factory reset and the firmware's own saves> <out: and a save of the user>
//      test_layout4m --chosen <flash image of that suite's --back> <network the chosen settings name>
// The boot is main.cpp's: bootSettings() of boot.cpp.
#include "acaux.h"
#include "acuart.h"
#include "autoname.h"
#include "boot.h"
#include "protodetect.h"
#include "proto/proto_aux.h"
#include "proto/proto_haier.h"
#include "proto/proto_midea.h"
#include "proto/proto_tcl.h"
#include "proto/registry.h"
#include "vault_test.h"
#include <ESP8266WiFi.h>
#include <umm_malloc/umm_heap_select.h>
#include <cstdlib>
#include <new>

// The frame log's allocation (acaux.cpp): the one array of its size, and the heap selected for it.
static int logAllocations = 0;
static bool logInIram = false;
void *operator new[](std::size_t size, const std::nothrow_t &) noexcept {
  if (size == AUX_LOG_ENTRIES * sizeof(AuxLogEntry)) {
    logAllocations++;
    logInIram = fakeIramSelected > 0;
  }
  return std::malloc(size);
}
void operator delete[](void *block) noexcept { std::free(block); }
void operator delete[](void *block, std::size_t) noexcept { std::free(block); }

uint32_t fake_ms = 1000;
EspStub ESP;
void diagFeed() {}
bool flashWriteActive() { return false; }  // no update runs here (web.h)
void delay(uint32_t ms) { fake_ms += ms; }
WiFiStub WiFi;

// ---- stubs: the UART, as a byte queue from the unit.
static Bytes fromAc;
bool acUartOpen(const LineSettings &) { fromAc.clear(); return true; }
bool acUartActive() { return true; }
int acUartAvailable() { return static_cast<int>(fromAc.size()); }
int acUartRead() {
  if (fromAc.empty()) return -1;
  const int b = fromAc.front();
  fromAc.erase(fromAc.begin());
  return b;
}
size_t acUartWrite(const uint8_t *, size_t n) { return n; }
void acUartFlush() {}
bool acUartCanSend() { return true; }

static void freshChip() {
  blank();
  flashchip->chip_size = fakeFlash.headerSize = 0x400000;
  fakeFlash.sketchSize = 0x89000;
}

static bool stored(const char *ssid) {
  Config c;
  return configReadStored(c) && !strcmp(c.wifi_ssid, ssid);
}

static BootMode mode;

// A normal reset: main.cpp's settings step. False with no stored settings.
static bool boot() {
  mode = bootSettings(BOOT_NORMAL);
  Config c;
  return configReadStored(c);
}

static bool saveSsid(const char *ssid) {
  strcpy(cfg.wifi_ssid, ssid);
  return configSave();
}

// A dongle moved to 4 MB with these settings: the 1 MB copy beside the 4 MB copies and the vault.
static void migrated(const char *ssid) {
  freshChip();
  put(OLD_A, settings(ssid), 1);
  boot();
}

// The flags of the newest vault record (vault.cpp: flags at 6, generation at 8); bit 0 marks a factory reset.
static bool resetMarked() {
  uint32_t a, b;
  memcpy(&a, at(SLOT_A + 8), 4);
  memcpy(&b, at(SLOT_B + 8), 4);
  if (a == 0xFFFFFFFF) a = 0;
  if (b == 0xFFFFFFFF) b = 0;
  return *at((b > a ? SLOT_B : SLOT_A) + 6) & 1;
}

static void advance(uint32_t ms) {
  for (uint32_t t = 0; t < ms; t += 10) {
    fake_ms += 10;
    if (AcProtocol *p = protoActive()) p->loop();
    detectLoop();
  }
}

// protodetect.cpp hears a Midea unit: two status replies in its listening window, and found() saves.
static void detectMidea() {
  static const char *MIDEA_STATUS =
      "AA 23 AC 8F 00 00 00 00 00 03 C0 01 48 50 00 00 00 3C 00 00 00 65 28 00 00 03 00 00 00 00 00 00 00 00 68 12";
  detectStart(false);
  advance(12000);
  for (int frame = 0; frame < 2; frame++) {
    const char *s = MIDEA_STATUS;
    unsigned x;
    for (int n; sscanf(s, " %2x%n", &x, &n) == 1; s += n) fromAc.push_back(static_cast<uint8_t>(x));
    advance(20);
  }
}

// A factory reset as the web page and the button do it, the boot it ends in, then what the firmware saves by itself:
// the detected protocol (protodetect.cpp found()), the self clean's dates, and more boots.
static void resetThenOwnSaves(const char *image, const char *quiet, const char *set) {
  freshChip();
  loadImage(image);
  expect(boot() && saveSsid("four"), "settings in the 4 MB build");
  expect(factoryReset(), "factory reset");
  expect(boot() && mode == BOOT_NORMAL, "the boot after it");
  expect(resetMarked(), "the reset is marked");
  const uint32_t before = configWriteCount();
  detectMidea();
  Config found;
  expect(configWriteCount() == before + 1 && configReadStored(found) && found.protocol == PROTO_MIDEA &&
             !strncmp(found.hostname, "midea-", 6),
         "detection saves the protocol and the name");
  expect(resetMarked(), "a detection save keeps the reset mark");
  expect(configStoreCleanArmedSince(cfg, 1798945200) && configStoreCleanSentDay(cfg, 20000), "self clean dates");
  cfg.protocol = PROTO_AUX;  // another protocol, the name left for the next boot to give
  expect(configSaveOwn() && boot() && !strncmp(cfg.hostname, "aux-", 4) && boot(), "named at boot");
  expect(vaultState() == VAULT_OK && vaultBeforeUpdate(), "vault current");
  expect(resetMarked(), "none of the firmware's own saves clears the mark");
  saveImage(quiet);
  expect(saveSsid("again4") && boot() && configSaveOwn(), "then the user saves settings");
  expect(!resetMarked(), "a setting the user saves clears it");
  saveImage(set);
}

int main(int argc, char **argv) {
  if (argc == 4 && !strcmp(argv[1], "--chosen")) {
    freshChip();
    loadImage(argv[2]);
    expect(boot() && mode == BOOT_NORMAL && !strcmp(cfg.wifi_ssid, argv[3]), "the chosen settings are in force");
    expect(vaultState() == VAULT_OK && vaultHas(argv[3]), "and in the vault");
    expect(boot() && !strcmp(cfg.wifi_ssid, argv[3]), "also after the next boot");
    printf("layout 4m after the choice (%s): %d checks, %d failed\n", argv[3], checks, fails);
    return fails ? 1 : 0;
  }
  if (argc != 5) return 2;
  auxLogBegin();
  expect(logAllocations == 1 && logInIram && !fakeIramSelected, "the frame log is in the second heap, deselected after");
  const uint8_t frame[3] = {0xBB, 0x00, 0x7E};
  auxLogRaw('R', frame, sizeof(frame));
  const AuxLogEntry kept = auxLogAt(0);
  expect(auxLogCount() == 1 && kept.dir == 'R' && kept.len == 3 && !memcmp(kept.data, frame, 3) && kept.ms == fake_ms,
         "an entry comes back as it was written");
  auxLogRelease();
  protoRegister(mideaModule);  // as main.cpp does; detection passes over the ones not registered
  protoRegister(auxModule);
  protoRegister(haierModule);
  protoRegister(tclModule);
  resetThenOwnSaves(argv[1], argv[3], argv[4]);

  // First boot after the transition.
  freshChip();
  loadImage(argv[1]);
  const Bytes oldA = sector(OLD_A), rf(at(KEPT), at(KEPT) + 0x4000), rf4(at(SDK_4M), at(SDK_4M) + 0x4000);
  Config chosen;
  expect(configReadStored(chosen) && !strcmp(chosen.wifi_ssid, "home") && !strcmp(chosen.web_pass, "secret"),
         "settings of the transition");
  expect(fakeFlash.writes == 0 && fakeFlash.erases == 0, "reading writes nothing");
  expect(boot(), "boot");
  Config primary;
  expect(configReadPrimary(primary) && !memcmp(&primary, &chosen, sizeof(chosen)), "in the 4 MB copies, unchanged");
  expect(vaultState() == VAULT_OK && vaultHas("home"), "vault current");
  expect(sector(OLD_A) == oldA && Bytes(at(KEPT), at(KEPT) + 0x4000) == rf &&
             Bytes(at(SDK_4M), at(SDK_4M) + 0x4000) == rf4 && untouched(0, NEW_B) && untouched(KEPT, SLOT_A),
         "1 MB copies, radio copies and SDK sectors untouched");
  int writes = fakeFlash.writes;
  boot();
  expect(fakeFlash.writes == writes, "second boot writes nothing");

  // Every save reaches the vault; a reboot keeps the last one, though the 1 MB copies still hold an earlier one.
  expect(saveSsid("four") && vaultHas("four") && stored("four"), "save reaches the vault");
  saveImage(argv[2]);
  expect(saveSsid("five") && boot() && !strcmp(cfg.wifi_ssid, "five"), "last save after a reboot");
  expect(configStoreCleanSentDay(cfg, 20000) && vaultState() == VAULT_OK, "single field save too");

  // A save the vault did not get: the copies are newer than it.
  fakeFlash.opsLeft = 3;  // the copy's erase and write succeed, then power is lost
  saveSsid("novault");
  fakeFlash.opsLeft = -1;
  expect(stored("novault"), "a save the vault missed still counts");
  expect(boot() && vaultHas("novault"), "and the vault catches up");

  // Rollback to the regular 1 MB firmware, a change there, and the 4 MB build put on without the transition.
  put(OLD_B, settings("back1m"), 2);
  expect(stored("back1m"), "a later 1 MB save wins");
  expect(boot() && vaultHas("back1m") && !strcmp(cfg.wifi_ssid, "back1m"), "and is taken over");
  memset(at(OLD_A), 0x5A, 0x1000);
  memset(at(OLD_B), 0x5A, 0x1000);
  expect(stored("back1m"), "old sectors overwritten by a larger sketch are ignored");

  // Vault only, 1 MB copies only, nothing.
  migrated("vaultonly");
  memset(at(OLD_A), 0xFF, 4096);
  memset(at(NEW_A), 0xFF, 4096);
  memset(at(NEW_B), 0xFF, 4096);
  expect(stored("vaultonly"), "from the vault alone");
  freshChip();
  put(OLD_A, settings("cable"), 1);
  expect(boot() && vaultHas("cable"), "from the 1 MB copies, no vault");
  freshChip();
  expect(!configReadStored(chosen) && !vaultHeld() && fakeFlash.writes == 0, "blank chip: defaults, nothing held");

  // A newer firmware's vault is never written over.
  migrated("good");
  *at(SLOT_A + 4) = 2;
  *at(SLOT_B + 4) = 2;
  const Bytes a = sector(SLOT_A), b = sector(SLOT_B);
  expect(stored("good"), "copies still give the settings");
  expect(saveSsid("goes") && vaultState() == VAULT_UNREADABLE && sector(SLOT_A) == a && sector(SLOT_B) == b,
         "newer vault untouched by a save");
  expect(!vaultBeforeUpdate(), "an update is refused unless overridden");

  // A damaged vault beside intact copies is written again.
  migrated("good");
  *at(SLOT_A + 40) ^= 1;
  expect(stored("good") && boot() && vaultHas("good"), "damaged vault repaired from the copies");

  // Wrong chip: reads only.
  migrated("good");
  fakeFlash.realSize = 0x100000;
  writes = fakeFlash.writes;
  expect(!vaultChipOk() && stored("good") && vaultBeforeUpdate() && fakeFlash.writes == writes, "1 MB chip: no write");
  fakeFlash.realSize = 0x400000;
  fakeFlash.headerSize = 0x100000;
  expect(!vaultChipOk(), "1 MB header");

  // Factory reset: defaults in both slots, and the 1 MB copies, which hold passwords, erased.
  migrated("secretnet");
  saveSsid("secretnet2");
  expect(configFactoryReset(), "factory reset");
  Config d;
  configDefaults(d);
  expect(stored(d.wifi_ssid), "defaults after reset");
  auto holds = [](const char *word) {
    const size_t n = strlen(word);
    for (size_t i = 0; i + n <= FAKE_FLASH_SIZE; i++)
      if (!memcmp(at(i), word, n)) return true;
    return false;
  };
  expect(!holds("secretnet") && !holds("secret"), "no old setting or password left in flash");
  expect(boot() && !strcmp(cfg.wifi_ssid, d.wifi_ssid), "and after a reboot");
  migrated("large");
  fakeFlash.sketchSize = 0xFB000;
  const Bytes keep = sector(OLD_A);
  expect(configFactoryReset() && sector(OLD_A) == keep && stored(d.wifi_ssid),
         "sketch over the old sectors: not erased, not taken back");

  // Power lost at every step of a factory reset: the settings before it or the defaults, nothing else.
  for (long cut = 1;; cut++) {
    migrated("before");
    fakeFlash.opsLeft = cut;
    configFactoryReset();
    const bool done = fakeFlash.opsLeft != 0;
    fakeFlash.opsLeft = -1;
    expect(stored("before") || stored(d.wifi_ssid), "reset cut: whole settings");
    if (done) break;
  }

  // Power lost at every step of the first boot's import, and of a save.
  for (long cut = 1;; cut++) {
    freshChip();
    put(OLD_A, settings("move"), 1);
    fakeFlash.opsLeft = cut;
    boot();
    const bool done = fakeFlash.opsLeft != 0;
    fakeFlash.opsLeft = -1;
    expect(stored("move"), "import cut: same settings");
    expect(boot() && vaultHas("move"), "import cut: completed at the next boot");
    if (done) break;
  }
  for (long cut = 1;; cut++) {
    migrated("one");
    fakeFlash.opsLeft = cut;
    saveSsid("two");
    const bool done = fakeFlash.opsLeft != 0;
    fakeFlash.opsLeft = -1;
    expect(stored("one") || stored("two"), "save cut: one of the two");
    expect(boot(), "save cut: next boot");
    Config kept;
    expect(vaultReadRecord(kept) && !strcmp(kept.wifi_ssid, cfg.wifi_ssid), "save cut: vault and copies agree");
    if (done) break;
  }

  // A factory reset that could not write the vault says so: a slot may still hold passwords.
  for (uint32_t slot : {SLOT_A, SLOT_B}) {
    migrated("kept");
    saveSsid("kept2");
    fakeFlash.eraseFailSector = slot / 4096;
    expect(!configFactoryReset(), "reset with a failing vault slot is not reported done");
    fakeFlash.eraseFailSector = -1;
    expect(configFactoryReset() && factoryReset(), "and is once the slot can be written");
  }
  expect(!fakeYields.wide, "no yield with the chip size raised");

  // Wrong chip: the boot goes to the compiled defaults and writes nothing.
  migrated("good");
  fakeFlash.realSize = 0x100000;
  writes = fakeFlash.writes;
  int erases = fakeFlash.erases;
  boot();
  expect(mode == BOOT_SAFE_DEFAULTS && !saveSsid("no") && fakeFlash.writes == writes && fakeFlash.erases == erases,
         "wrong chip: held");
  fakeFlash.realSize = 0x400000;

  // Vault that cannot be read and no copy anywhere: held, not run on defaults, not written until a factory reset.
  migrated("gone");
  for (uint32_t s : {OLD_A, OLD_B, NEW_A, NEW_B}) memset(at(s), 0xFF, 4096);
  *at(SLOT_A + 40) ^= 1;
  *at(SLOT_B + 40) = 0;
  const Bytes da = sector(SLOT_A), db = sector(SLOT_B);
  writes = fakeFlash.writes;
  erases = fakeFlash.erases;
  for (int reboot = 0; reboot < 3; reboot++) {
    boot();
    expect(mode == BOOT_SAFE_DEFAULTS && vaultHeld() && vaultState() == VAULT_UNREADABLE, "held, also after a reset");
    expect(!saveSsid("typed") && !configStoreCleanSentDay(cfg, 20000), "no save is taken");
    expect(sector(SLOT_A) == da && sector(SLOT_B) == db && fakeFlash.writes == writes && fakeFlash.erases == erases,
           "nothing written: the vault stays as it is");
  }
  expect(configFactoryReset() && !vaultHeld() && vaultState() == VAULT_OK && stored(d.wifi_ssid),
         "a factory reset writes it again");
  boot();
  expect(mode == BOOT_NORMAL && saveSsid("again") && vaultHas("again"), "and normal work after it");

  // "Unit holds its own temperature in AUTO" switched off is in the vault and stays after a boot. A later save by the
  // 1 MB build, whose record never held the mark, is taken as a whole: on.
  migrated("auto");
  expect(auxAutoOwn(cfg), "auto: on after the move");
  memcpy(cfg.aux_auto_mark, AUX_AUTO_SEND, 3);
  Config held;
  expect(configSave() && vaultReadRecord(held) && !auxAutoOwn(held), "auto: off reaches the vault");
  expect(boot() && !auxAutoOwn(cfg), "auto: still off after a boot");
  put(OLD_B, settings("back1m"), 2);
  expect(boot() && !strcmp(cfg.wifi_ssid, "back1m") && auxAutoOwn(cfg) && vaultReadRecord(held) && auxAutoOwn(held),
         "auto: the 1 MB build's later save is on");

  printf("layout 4m: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
