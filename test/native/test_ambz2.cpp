// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of the AmebaZ2 side (src/hal/ambz2/): src/config.cpp on its settings store, the store's address
// limits and the boot-state rules of bootstate.h. Built with NO_SITE_SECRETS. Build and run: sh test/native/run.sh
#include "build_defaults.h"
#include "config.h"
#include "settings.h"
#include "hal/board.h"
#include "hal/store.h"
#include "bootstate.h"

uint32_t fake_ms = 1000;
EspStub ESP;
FakeLt fakeLt;

static int fails = 0, checks = 0;
static void expect(bool ok, const char *what) { checks++; if (!ok) { fails++; printf("FAIL: %s\n", what); } }

static const uint32_t A = 0x1D0000, B = 0x1D1000, BOOT = 0x1D2000;
static uint8_t before[FakeLt::SIZE];

static void blank() {
  memset(fakeLt.mem, 0xA5, sizeof(fakeLt.mem));        // everything that is not ours holds other data
  memset(fakeLt.mem + A, 0xFF, 3 * 4096);              // our sectors are erased, as in the dump
  fakeLt.erases = fakeLt.writes = 0;
  fakeLt.eraseFails = fakeLt.writeFails = false;
  fakeLt.writeLimit = -1;
  memcpy(before, fakeLt.mem, sizeof(before));
}

static bool othersUntouched() {
  return !memcmp(before, fakeLt.mem, A) &&
         !memcmp(before + 0x1D3000, fakeLt.mem + 0x1D3000, FakeLt::SIZE - 0x1D3000);
}

static bool save(const char *ssid) {
  strcpy(cfg.wifi_ssid, ssid);
  return configSave();
}

static bool stored(const char *ssid) {
  Config s;
  return configReadStored(s) && !strcmp(s.wifi_ssid, ssid);
}

static void testStore() {
  using namespace hal::store;
  blank();
  expect(hasCopyB() && copyOffset(0) == A && copyOffset(1) == B && BOOT_OFFSET == BOOT, "sectors");
  uint32_t word = 0;
  // Every block outside the three sectors and the signed build's two-switch sector is refused without a flash call.
  int refused = 0, blocks = 0;
  for (uint32_t at = 0; at < FakeLt::SIZE; at += 4096) {
    if ((at >= A && at < 0x1D3000) || at == 0x1D5000) continue;
    blocks++;
    if (!erase(at) && !write(at, &word, 4)) refused++;
  }
  expect(refused == blocks && fakeLt.erases == 0 && fakeLt.writes == 0, "nothing outside the own sectors");
  expect(!erase(A + 4) && !erase(0xFFFFF000) && fakeLt.erases == 0, "unaligned or wrapping erase");
  expect(!write(0x1D2FFC, &word, 8) && !write(A, &word, 0xFFFFFFFC) && fakeLt.writes == 0, "write past the end");
  expect(write(0x1D2FFC, &word, 4) && erase(BOOT), "the last word is writable");
  expect(wipeLargerLayout() && othersUntouched(), "no other layout");
  expect(PREFS_OFFSET == 0x1D5000 && !write(0x1D4FFC, &word, 4) && !write(0x1D5FFC, &word, 8) && erase(0x1D5000) &&
             write(0x1D5FFC, &word, 4) && !erase(0x1D6000),
         "the two switches' sector, and nothing beside it");
}

static void testConfig() {
  blank();
  expect(!configLoad(), "an erased store gives defaults");
  expect(cfg.uart_mode == UART_AC && cfg.led_pin == -1 && cfg.button_pin == -1 && !cfg.wifi_ssid[0] &&
             !cfg.wifi_pass[0],
         "defaults of this board");
  expect(save("one") && stored("one"), "first save");
  expect(save("two") && stored("two"), "second save");
  expect(othersUntouched(), "saves stay in the own sectors");

  // Power goes during the write of the third save: the second stays.
  fakeLt.writeLimit = 100;
  expect(!save("three"), "a torn write is reported");
  fakeLt.writeLimit = -1;
  expect(stored("two"), "the intact copy counts");
  fakeLt.eraseFails = true;
  expect(!save("four") && stored("two"), "a failed erase keeps the copy");
  fakeLt.eraseFails = false;
  expect(save("five") && stored("five"), "saving works again");

  expect(configFactoryReset(), "factory reset");
  expect(stored(""), "defaults stored");
  expect(othersUntouched(), "factory reset stays in the own sectors");
}

static std::string apply(const Config &was, Config &n, const char *key, const char *value) {
  n = was;
  return settingsApply(was, n, {JsonField{key, J_TEXT, value}}, false, LiveNet()).error;
}

// The settings rules with this board's pins and its one wiring: a fresh record can be saved from the web page.
static void testSettings() {
  Config was, n;
  configDefaults(was);
  expect(apply(was, n, "wifi_ssid", "net").empty() && !strcmp(n.wifi_ssid, "net"), "a fresh record takes the network");
  expect(apply(was, n, "uart_mode", "0").empty(), "the one wiring, UART0");
  expect(!apply(was, n, "uart_mode", "1").empty(), "no other wiring");
  expect(apply(was, n, "led_pin", "17").empty() && n.led_pin == 17, "a free pin takes the LED");
  int refused = 0;
  for (const char *pin : {"0", "1", "2", "3", "7", "8", "9", "10", "11", "12", "13", "14", "15", "16"})
    if (!apply(was, n, "led_pin", pin).empty() && !apply(was, n, "button_pin", pin).empty()) refused++;
  expect(refused == 14, "strap, flash, log port and AC candidate pins are refused");
  expect(settingsBoardPin(UART_AC, 14) == -1 && settingsBoardPin(UART_AC, 20) == 20, "a stored pin is filtered");
}

static void testBoot() {
  using namespace ambz2boot;
  Record r;
  bool write = true;
  memset(&r, 0xFF, sizeof(r));
  expect(onBoot(r, true, write) == BOOT_NORMAL && !write, "erased sector at power-on needs no write");

  memset(&r, 0xFF, sizeof(r));
  expect(onBoot(r, false, write) == BOOT_NORMAL && write && r.crashes == 1 && valid(r), "an unannounced reset counts");
  expect(onBoot(r, false, write) == BOOT_NORMAL && r.crashes == 2, "second");
  expect(onBoot(r, false, write) == BOOT_SAFE && r.crashes == 3, "third: safe mode");
  onBoot(r, false, write);
  onBoot(r, false, write);
  expect(onBoot(r, false, write) == BOOT_SAFE_DEFAULTS && r.crashes == 6, "sixth: safe mode with defaults");
  for (int i = 0; i < 400; i++) onBoot(r, false, write);
  expect(r.crashes == 0xFF, "the count saturates");

  r.flags = DELIBERATE;
  seal(r);
  expect(onBoot(r, false, write) == BOOT_SAFE_DEFAULTS && r.crashes == 0xFF && r.flags == 0 && write,
         "an announced restart does not count and keeps the count");
  expect(onBoot(r, true, write) == BOOT_NORMAL && r.crashes == 0 && write, "power-on clears the count");
  expect(onBoot(r, true, write) == BOOT_NORMAL && !write, "nothing changed: no write");

  r.flags = DELIBERATE | FORCE_SAFE;
  seal(r);
  expect(onBoot(r, false, write) == BOOT_SAFE && r.crashes == 0, "forced safe mode");
  expect(onBoot(r, false, write) == BOOT_NORMAL && r.crashes == 1, "forced only once");

  r.clean.ok_day = 100;
  r.run.night = 101;
  r.flags = DELIBERATE;
  seal(r);
  onBoot(r, false, write);
  expect(r.clean.ok_day == 100 && r.run.night == 101, "self clean records survive a restart");
  onBoot(r, true, write);
  expect(r.clean.ok_day == 0 && r.run.night == 0, "and are dropped at power-on");

  r.crashes = 2;
  r.check ^= 1;
  expect(onBoot(r, false, write) == BOOT_NORMAL && r.crashes == 1, "a damaged record starts over");
}

int main() {
  testStore();
  testConfig();
  testSettings();
  testBoot();
  printf("ambz2: %d checks, %d failures\n", checks, fails);
  return fails ? 1 : 0;
}
