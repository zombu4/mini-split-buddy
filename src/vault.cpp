// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// vault.cpp - see vault.h.
//
// A vault record names, for each layout, the crc of the record that layout's own two copies held when they last
// agreed with the vault (last_1m, last_4m). A copy set whose record differs from that was saved afterwards and is
// newer than the vault; one that still matches it is not, so the vault counts.
#include "vault.h"
#include <memory>
#include "flashwide.h"
#ifdef MSB_ONLINE_UPDATE
#include "hal/esp8266/tls_budget.h"
#endif
#include <spi_flash_geometry.h>  // SPI_FLASH_SEC_SIZE

namespace {

const uint32_t SEC = SPI_FLASH_SEC_SIZE;
const uint32_t CHIP_4M = 0x400000;
const uint32_t ZONE = 0x3F0000;      // ld/eagle.flash.4m.vault.ld: _FS_end 0x405F0000
const uint32_t ZONE_END = 0x3F8000;
const uint32_t SLOT_A = 0x3F6000;    // slot B is the next sector
const uint32_t MAGIC = 0x544C5641;   // "AVLT"
const uint16_t FORMAT = 1;
const uint16_t FLAG_RESET = 1;       // nothing was set since a factory reset

struct Record {
  uint32_t magic;  // written after everything else
  uint16_t format;
  uint16_t flags;
  uint32_t generation;
  uint32_t last_1m;
  uint32_t last_4m;
  uint32_t rf_crc[4];  // CRC32 of the four sectors 0xFC000-0xFFFFF as copied
  Config config;
  uint32_t crc;        // CRC32 of everything before it
};
static_assert(sizeof(Record) % 4 == 0 && sizeof(Record) <= SPI_FLASH_SEC_SIZE, "vault record");
// A record of another CONFIG_VERSION needs a conversion here.
static_assert(CONFIG_VERSION == 5, "convert a version-5 vault record");
#ifdef MSB_ONLINE_UPDATE
static_assert(sizeof(Record) == tlsbudget::VAULT_RECORD, "vault record size: tls_budget.h");
#endif

enum { SLOT_NONE = -1, SLOT_NEWER = -2, SLOT_DAMAGED = -3 };

VaultState state = VAULT_NONE;

bool rd(uint32_t at, void *to, size_t n) {
  Wide w;
  return ESP.flashRead(at, static_cast<uint32_t *>(to), n);
}

// Every write of this file goes through these two: the reserved zone, and in the transition firmware the four
// sectors of the 4 MB layout's SDK area. Nothing below 0x3F0000 can be erased or written here.
bool mayWrite(uint32_t at, size_t n) {
  if (at >= ZONE && at + n <= ZONE_END) return true;
#ifdef MSB_TRANSITION
  if (at >= 0x3FC000 && at + n <= CHIP_4M) return true;
#endif
  return false;
}

bool wr(uint32_t at, const void *from, size_t n) {
  if (!mayWrite(at, n)) return false;
  Wide w;
  return ESP.flashWrite(at, static_cast<const uint32_t *>(from), n);
}

// Up to nine sectors are written in one go; between them the SDK gets the processor and the watchdogs are fed. The
// chip size is the running image's again by then.
bool er(uint32_t at) {
  if (!mayWrite(at, SEC)) return false;
  bool ok;
  {
    Wide w;
    ok = ESP.flashEraseSector(at / SEC);
  }
  yield();
  return ok;
}

// True if sectors a and b were read and hold the same bytes. ok is cleared if a read failed.
bool same(uint32_t a, uint32_t b, bool &ok) {
  uint32_t x[32], y[32];
  for (uint32_t off = 0; off < SEC; off += sizeof(x)) {
    if (!rd(a + off, x, sizeof(x)) || !rd(b + off, y, sizeof(y))) {
      ok = false;
      return false;
    }
    if (memcmp(x, y, sizeof(x))) return false;
  }
  return true;
}

// The real chip size (Esp.cpp:289-292) must be 4 MB, and sector 0 must not appear again at 1 MB or 2 MB, as it does
// on a smaller chip that reports a false size.
bool usable() {
  if (ESP.getFlashChipRealSize() < CHIP_4M) return false;
  bool ok = true;
  return !same(0, 0x100000, ok) && !same(0, 0x200000, ok) && ok;
}

uint32_t recordCrc(const Record &r) {
  return configCrcBytes(reinterpret_cast<const uint8_t *>(&r), offsetof(Record, crc));
}

// The newest intact record into r, returning its slot. SLOT_NEWER: a slot could not be read or holds a newer format
// or settings version; nothing may be written then. SLOT_DAMAGED: no intact record, but not blank either.
int newest(Record &r) {
  std::unique_ptr<Record> t(new Record);
  int best = SLOT_NONE;
  bool damaged = false;
  for (int i = 0; i < 2; i++) {
    if (!rd(SLOT_A + i * SEC, t.get(), sizeof(Record))) return SLOT_NEWER;
    if (t->magic != MAGIC) continue;
    if (t->format > FORMAT) return SLOT_NEWER;
    if (t->format != FORMAT || t->crc != recordCrc(*t)) {
      damaged = true;
      continue;
    }
    if (t->config.version > CONFIG_VERSION) return SLOT_NEWER;
    if (t->config.version != CONFIG_VERSION || t->config.crc != configCrc(t->config)) {
      damaged = true;
      continue;
    }
    if (best < 0 || static_cast<int32_t>(t->generation - r.generation) > 0) {
      memcpy(&r, t.get(), sizeof(Record));
      best = i;
    }
  }
  return best == SLOT_NONE && damaged ? SLOT_DAMAGED : best;
}

// Erase the slot, write everything but the magic, the magic last, and read the whole slot back.
bool writeSlot(int slot, const Record &r) {
  const uint32_t at = SLOT_A + slot * SEC;
  const uint32_t *w = reinterpret_cast<const uint32_t *>(&r);
  if (!er(at) || !wr(at + 4, w + 1, sizeof(Record) - 4) || !wr(at, w, 4)) return false;
  std::unique_ptr<Record> t(new Record);
  return rd(at, t.get(), sizeof(Record)) && !memcmp(t.get(), &r, sizeof(Record));
}

// Stores n, made from cur (the newest record, in slot), in the other slot; nothing is written if it says the same.
// A factory reset writes both slots, so that no earlier password stays.
bool put(Record &n, const Record &cur, int slot, bool reset) {
  if (!reset && slot >= 0 && !memcmp(&n, &cur, offsetof(Record, crc))) return true;
  n.magic = MAGIC;
  n.format = FORMAT;
  n.generation = slot >= 0 ? cur.generation + 1 : 1;
  n.crc = recordCrc(n);
  const int target = slot == 0 ? 1 : 0;
  return writeSlot(target, n) && (!reset || writeSlot(1 - target, n));
}

#ifdef MSB_TRANSITION
const uint32_t SDK_1M = 0xFC000;   // eagle.flash.1m64.ld: rfcal 0x402FC000, wifi 0x402FD000
const uint32_t SDK_4M = 0x3FC000;  // ld/eagle.flash.4m.vault.ld: rfcal 0x405FC000, wifi 0x405FD000
const uint32_t RF_KEPT = ZONE;

// Erase, write and read back one sector from another, unless it already holds the same.
bool copySector(uint32_t from, uint32_t to) {
  bool ok = true;
  if (same(from, to, ok)) return true;
  if (!ok || !er(to)) return false;
  uint32_t x[32];
  for (uint32_t off = 0; off < SEC; off += sizeof(x))
    if (!rd(from + off, x, sizeof(x)) || !wr(to + off, x, sizeof(x))) return false;
  return same(from, to, ok);
}

bool sectorCrc(uint32_t at, uint32_t &crc) {
  std::unique_ptr<uint32_t[]> b(new uint32_t[SEC / 4]);
  if (!rd(at, b.get(), SEC)) return false;
  crc = configCrcBytes(reinterpret_cast<const uint8_t *>(b.get()), SEC);
  return true;
}

// The kept copy and the 4 MB layout's sectors, both as the running SDK's sectors are now.
bool copyRadio(uint32_t crcs[4]) {
  for (int i = 0; i < 4; i++) {
    const uint32_t src = SDK_1M + i * SEC;
    yield();
    if (!copySector(src, RF_KEPT + i * SEC) || !copySector(src, SDK_4M + i * SEC) || !sectorCrc(src, crcs[i]))
      return false;
  }
  return true;
}
bool differs = false;
#endif

#ifdef MSB_LAYOUT_4M
bool held = false;
#endif

}  // namespace

VaultState vaultState() { return state; }

const char *vaultStateName() {
  static const char *const NAMES[] = {"unsupported", "none",       "verified", "behind",
                                      "failed",      "unreadable", "choose",   "unchecked"};
  return NAMES[state];
}

bool vaultReadRecord(Config &out) {
  std::unique_ptr<Record> r(new Record);
  if (!usable() || newest(*r) < 0) return false;
  memcpy(&out, &r->config, sizeof(Config));
  return true;
}

#ifdef MSB_TRANSITION
bool vaultDiffers() { return differs; }

void vaultInspect() {
  std::unique_ptr<Record> r(new Record);
  if (!usable()) {
    state = VAULT_UNSUPPORTED;
    return;
  }
  const int slot = newest(*r);
  state = slot >= 0 ? VAULT_UNCHECKED : slot == SLOT_NONE ? VAULT_NONE : VAULT_UNREADABLE;
}

bool vaultRefresh(Config &out, VaultChoice choice) {
  // p: the record of the 1 MB layout. q: the record of the 4 MB layout's copies, left there by an earlier stay.
  std::unique_ptr<Config> p(new Config), q(new Config);
  const bool have = configReadStored(*p);
  if (have) memcpy(&out, p.get(), sizeof(Config));
  differs = false;
  if (!usable()) {
    state = VAULT_UNSUPPORTED;
    return have;
  }
  bool have4;
  {
    Wide w;  // configReadNew() does not yield
    have4 = configReadNew(*q);
  }
  std::unique_ptr<Record> cur(new Record), n(new Record);
  memset(cur.get(), 0, sizeof(Record));
  const int slot = newest(*cur);
  // Defaults and unreadable states never reach the vault: without an intact record there is nothing to put there.
  if (slot == SLOT_NEWER || (slot == SLOT_DAMAGED && !have)) {
    state = VAULT_UNREADABLE;
    return have;
  }
  const bool known = slot >= 0;
  if (!have && !known && !have4) {
    state = VAULT_NONE;
    return false;
  }
  if (known)
    memcpy(n.get(), cur.get(), sizeof(Record));
  else
    memset(n.get(), 0, sizeof(Record));
  // The 4 MB build's side, by the rule of vaultChoose(): its copies if saved since the vault last saw them, else the
  // vault. With no intact vault record the copies may be old ones, so they count as that side and not as seen.
  const bool newer4 = have4 && (!known || q->crc != cur->last_4m);
  if (newer4) {
    memcpy(&n->config, q.get(), sizeof(Config));
    n->flags = 0;
    n->last_4m = q->crc;
  }
  const bool new1 = have && (!known || p->crc != cur->last_1m);
  const bool new4 = (newer4 || known) && !(n->flags & FLAG_RESET) && n->config.crc != n->last_1m;
  // Both sides saved other settings since they last agreed: the user says which of them the 4 MB build gets.
  bool conflict = new1 && new4 && n->config.crc != p->crc;
  if (new1 && (!conflict || choice == CHOOSE_1M)) {
    memcpy(&n->config, p.get(), sizeof(Config));
    n->flags = 0;
    n->last_1m = p->crc;
    if (have4) n->last_4m = q->crc;
    conflict = false;
  } else if (conflict && choice == CHOOSE_4M) {
    n->last_1m = p->crc;
    conflict = false;
  }
  if (!have) memcpy(&out, &n->config, sizeof(Config));
  differs = have && n->config.crc != p->crc;
  state = copyRadio(n->rf_crc) && put(*n, *cur, slot, false) ? (conflict ? VAULT_CHOOSE : VAULT_OK) : VAULT_FAILED;
  return true;
}
#endif

#ifdef MSB_LAYOUT_4M
bool vaultChipOk() { return ESP.getFlashChipRealSize() >= CHIP_4M && ESP.getFlashChipSize() == CHIP_4M; }

bool vaultHeld() { return held; }

bool vaultChoose(Config &out) {
  std::unique_ptr<Config> p(new Config), o(new Config);
  const bool hp = configReadPrimary(*p);
  const bool ho = configReadOld(*o);
  std::unique_ptr<Record> v(new Record);
  const bool reach = vaultChipOk() && usable();
  const int slot = reach ? newest(*v) : SLOT_NEWER;
  const Config *pick = nullptr;
  if (slot >= 0) {
    if (hp && p->crc != v->last_4m) pick = p.get();
    else if (ho && o->crc != v->last_1m) pick = o.get();
    else pick = &v->config;
    state = pick->crc == v->config.crc ? VAULT_OK : VAULT_BEHIND;
  } else {
    if (hp) pick = p.get();
    else if (ho) pick = o.get();
    state = !reach ? VAULT_UNSUPPORTED : slot == SLOT_NONE ? VAULT_NONE : VAULT_UNREADABLE;
  }
  held = !pick && slot != SLOT_NONE;
  if (!pick) return false;
  memcpy(&out, pick, sizeof(Config));
  return true;
}

void vaultStored(const Config &c, bool reset, bool own) {
  if (!vaultChipOk() || !usable()) {
    state = VAULT_UNSUPPORTED;
    return;
  }
  std::unique_ptr<Record> cur(new Record), n(new Record);
  memset(cur.get(), 0, sizeof(Record));
  const int slot = newest(*cur);
  // A factory reset is the one thing that writes over a vault that cannot be read.
  if (!reset && (slot == SLOT_NEWER || held)) {
    state = VAULT_UNREADABLE;
    return;
  }
  if (slot >= 0)
    memcpy(n.get(), cur.get(), sizeof(Record));
  else
    memset(n.get(), 0, sizeof(Record));
  // Read before the record takes c. The boot after a reset saves the same record again, and detection and the self
  // clean save by themselves; neither is a setting the user made, so the mark of the reset stays.
  const bool untouched = slot >= 0 && (cur->flags & FLAG_RESET) && (own || c.crc == cur->config.crc);
  memcpy(&n->config, &c, sizeof(Config));
  n->flags = reset || untouched ? FLAG_RESET : 0;
  // What the copies of both layouts hold now has been seen (vaultChoose), so neither counts as newer later.
  std::unique_ptr<Config> seen(new Config);
  if (configReadPrimary(*seen)) n->last_4m = seen->crc;
  if (configReadOld(*seen)) n->last_1m = seen->crc;
  state = put(*n, *cur, slot, reset) ? VAULT_OK : VAULT_FAILED;
  if (reset && state == VAULT_OK) held = false;
}

bool vaultBeforeUpdate() {
  std::unique_ptr<Config> c(new Config);
  if (!vaultChipOk() || !configReadStored(*c)) return true;  // nothing the vault could keep
  vaultStored(*c, false);
  return state == VAULT_OK;
}
#endif
