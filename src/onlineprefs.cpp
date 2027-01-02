// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// onlineprefs.cpp - see onlineprefs.h.
#include <Arduino.h>
#include <cstring>
#include "onlineprefs.h"
#include "config.h"
#include "hal/store.h"
#include "web.h"
#include "vault.h"

namespace {
const uint32_t VERSION = 1;
const uint8_t CLOUD_ON = 16, CLOUD_BELONGS = 32, CLOUD_BITS = CLOUD_ON | CLOUD_BELONGS;

struct Record {
  char magic[4];
  uint8_t version, flags, zero[2];
  uint32_t requestedAt;
  uint32_t crc;
};

uint32_t crc32of(const uint8_t *data, size_t n) {
  uint32_t crc = 0xFFFFFFFF;
  for (size_t i = 0; i < n; i++) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; bit++) crc = crc >> 1 ^ (0xEDB88320u & (0u - (crc & 1)));
  }
  return ~crc;
}

// The sector is this chip's: a 4 MB build on a smaller chip has none (vaultChipOk).
bool usable() {
  return vaultChipOk();
}

bool read(Record &r) {
  uint32_t words[sizeof(Record) / 4];
  if (!usable() || !hal::store::read(hal::store::PREFS_OFFSET, words, sizeof(words))) return false;
  memcpy(&r, words, sizeof(r));
  return true;
}

bool blank(const Record &r) {
  const uint8_t *b = reinterpret_cast<const uint8_t *>(&r);
  for (size_t i = 0; i < sizeof(r); i++)
    if (b[i] != 0xFF) return false;
  return true;
}

bool valid(const Record &r) {
  return !memcmp(r.magic, "MSBO", 4) && r.version == VERSION && !r.zero[0] && !r.zero[1] &&
         r.crc == crc32of(reinterpret_cast<const uint8_t *>(&r), offsetof(Record, crc));
}

// The switches of p and the cloud link's two bits, written and read back.
bool write(const OnlinePrefs &p, uint8_t cloud) {
  const uint8_t flags = (p.daily ? 1 : 0) | (p.offerPre ? 2 : 0) | (p.unsignedAllowed ? 4 : 0) |
                        (p.offPending ? 8 : 0) | cloud;
  Record r = {{'M', 'S', 'B', 'O'}, VERSION, flags, {0, 0}, p.offRequestedAt, 0};
  r.crc = crc32of(reinterpret_cast<const uint8_t *>(&r), offsetof(Record, crc));
  uint32_t words[sizeof(Record) / 4];
  memcpy(words, &r, sizeof(r));
  if (!hal::store::erase(hal::store::PREFS_OFFSET) ||
      !hal::store::write(hal::store::PREFS_OFFSET, words, sizeof(words)))
    return false;
  Record stored;
  return read(stored) && !memcmp(&stored, &r, sizeof(r));
}
}

OnlinePrefs onlinePrefsLoad() {
  OnlinePrefs p;
  Record r;
  if (!read(r) || !valid(r)) return p;
  p.daily = r.flags & 1;
  p.offerPre = r.flags & 2;
  p.unsignedAllowed = r.flags & 4;
  p.offPending = r.flags & 8;
  p.offRequestedAt = r.requestedAt;
  return p;
}

bool onlinePrefsSave(const OnlinePrefs &p) {
  if (!usable() || flashWriteActive()) return false;
  Record old;
  return write(p, read(old) && valid(old) ? old.flags & CLOUD_BITS : 0);
}

bool cloudBitsGet(bool &on, bool &belongs) {
  on = belongs = false;
  Record r;
  if (!read(r)) return false;
  if (!valid(r)) return true;
  on = r.flags & CLOUD_ON;
  belongs = r.flags & CLOUD_BELONGS;
  return true;
}

bool cloudBitsSet(bool on, bool belongs) {
  if (!usable() || flashWriteActive()) return false;
  bool wasOn, wasBelonging;
  if (!cloudBitsGet(wasOn, wasBelonging)) return false;
  if (wasOn == on && wasBelonging == belongs) return true;
  return write(onlinePrefsLoad(), (on ? CLOUD_ON : 0) | (belongs ? CLOUD_BELONGS : 0));
}

bool onlinePrefsErase() {
  Record r;
  if (!usable()) return true;
  if (!read(r)) return false;
  return blank(r) || hal::store::erase(hal::store::PREFS_OFFSET);
}
