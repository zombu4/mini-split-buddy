// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// What the transition suite of release v2.1.0 (its own copy of this file) and test_layout4m.cpp share: a 4 MB chip in RAM with the settings sectors of both layouts
// and the vault's sectors.
#pragma once
#include "build_defaults.h"
#include "config.h"
#include "vault.h"
#include <vector>

static int fails = 0, checks = 0;
static void expect(bool ok, const char *what) { checks++; if (!ok) { fails++; printf("FAIL: %s\n", what); } }

static const uint32_t OLD_A = 0xFB000, OLD_B = 0xFA000;   // the 1 MB layout's settings copies
static const uint32_t NEW_A = 0x3FB000, NEW_B = 0x3EF000;  // the 4 MB layout's
static const uint32_t SDK_1M = 0xFC000, SDK_4M = 0x3FC000, KEPT = 0x3F0000;
static const uint32_t SLOT_A = 0x3F6000, SLOT_B = 0x3F7000;

static uint8_t *at(uint32_t address) { return fakeFlash.mem + address; }

static void blank() {
  memset(fakeFlash.mem, 0xFF, sizeof(fakeFlash.mem));
  memset(fakeFlash.touched, 0, sizeof(fakeFlash.touched));
  fakeFlash.erases = fakeFlash.writes = 0;
  fakeFlash.readFailSector = fakeFlash.eraseFailSector = -1;
  fakeFlash.eraseFails = fakeFlash.eraseFailOnce = fakeFlash.writeFails = false;
  fakeFlash.writeLimit = -1;
  fakeFlash.cutEraseByte = -1;
  fakeFlash.opsLeft = -1;
  fakeFlash.realSize = fakeFlash.physical = FAKE_FLASH_SIZE;
  fakeFlash.sketchSize = 0x58000;
  // Sector 0 holds the bootloader on a dongle and is never blank; the address check compares it (vault.cpp).
  for (int i = 0; i < 4096; i++) fakeFlash.mem[i] = static_cast<uint8_t>(i * 7);
}

static Config settings(const char *ssid) {
  Config c;
  configDefaults(c);
  strcpy(c.wifi_ssid, ssid);
  strcpy(c.web_pass, "secret");
  c.crc = configCrc(c);
  return c;
}

// A record with its trailer in a sector, as a save with that sequence number leaves it.
static void put(uint32_t address, const Config &c, uint32_t seq) {
  ConfigTrailer t = {CONFIG_TRAILER_MAGIC, seq, c.crc, 0, 0};
  t.crc = configCrcBytes(reinterpret_cast<const uint8_t *>(&t), offsetof(ConfigTrailer, crc));
  memset(at(address), 0xFF, 4096);
  memcpy(at(address), &c, sizeof(c));
  memcpy(at(address) + sizeof(c), &t, sizeof(t));
}

static bool vaultHas(const char *ssid) {
  Config c;
  return vaultReadRecord(c) && !strcmp(c.wifi_ssid, ssid);
}

static void fillSdk() {
  for (int i = 0; i < 0x4000; i++) *at(SDK_1M + i) = static_cast<uint8_t>(i * 13 + (i >> 8));
}

// True if no erase or write reached a sector from lo up to (not including) hi.
static bool untouched(uint32_t lo, uint32_t hi) {
  for (uint32_t s = lo / 4096; s < hi / 4096; s++)
    if (fakeFlash.touched[s]) return false;
  return true;
}

typedef std::vector<uint8_t> Bytes;

static Bytes load(const char *path) {
  FILE *f = fopen(path, "rb");
  Bytes b;
  for (int c; f && (c = fgetc(f)) != EOF;) b.push_back(static_cast<uint8_t>(c));
  if (f) fclose(f);
  return b;
}

static Bytes sector(uint32_t address) { return Bytes(at(address), at(address) + 4096); }

static void saveImage(const char *path) {
  FILE *f = fopen(path, "wb");
  expect(f && fwrite(fakeFlash.mem, 1, FAKE_FLASH_SIZE, f) == FAKE_FLASH_SIZE, "flash image written");
  if (f) fclose(f);
}

static void loadImage(const char *path) {
  const Bytes b = load(path);
  expect(b.size() == FAKE_FLASH_SIZE, "flash image read");
  if (b.size() == FAKE_FLASH_SIZE) memcpy(fakeFlash.mem, b.data(), FAKE_FLASH_SIZE);
}

// What a save in the 4 MB build leaves: the record in one of its copies and in a vault slot, both as seen there
// (vault.cpp: magic, format, flags, generation, last_1m, last_4m, rf_crc[4], config, crc). last_1m stays.
static void fourSaved(const Config &c, uint16_t flags = 0) {
  put(NEW_A, c, 100);
  uint8_t slot[4096];
  memcpy(slot, at(SLOT_A), sizeof(slot));
  const uint32_t generation = 50;
  memcpy(slot + 6, &flags, 2);
  memcpy(slot + 8, &generation, 4);
  memcpy(slot + 16, &c.crc, 4);
  memcpy(slot + 36, &c, sizeof(c));
  const uint32_t crc = configCrcBytes(slot, 36 + sizeof(Config));
  memcpy(slot + 36 + sizeof(Config), &crc, 4);
  memcpy(at(SLOT_B), slot, sizeof(slot));
}
