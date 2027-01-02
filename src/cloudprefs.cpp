// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// cloudprefs.cpp - see cloudprefs.h.
#include <Arduino.h>
#include <cstring>
#include <memory>
#include <new>
#include "cloudprefs.h"
#include "config.h"
#include "onlineprefs.h"
#include "vault.h"
#include "web.h"
#include "hal/store.h"

namespace {
bool stopped = false;  // cloudPrefsStop()

const uint32_t OFFSET[2] = {hal::store::CLOUD_OFFSET_A, hal::store::CLOUD_OFFSET_B};
const uint32_t LINK_AT = sizeof(CloudRecord);  // where the link part stands in a copy
const uint32_t IDENT_AT = LINK_AT + sizeof(CloudLinking);  // and the login name block
const size_t STORED = IDENT_AT + sizeof(CloudIdent);

// CRC-32 as configCrcBytes(), taken up piece by piece: start with 0xFFFFFFFF, invert the result.
uint32_t crcMore(uint32_t crc, const uint8_t *p, size_t n) {
  for (size_t i = 0; i < n; i++) {
    crc ^= p[i];
    for (int bit = 0; bit < 8; bit++) crc = crc >> 1 ^ (0xEDB88320u & (0u - (crc & 1)));
  }
  return crc;
}

struct Copy {
  CloudStored state;
  uint32_t generation;
  bool readable;  // the flash read succeeded
  bool blank;     // every byte erased
  bool newer;     // written by another firmware: a version this one does not know
};

// One copy, read in pieces so that no second record stands on the stack.
Copy look(int i) {
  Copy c = {CLOUD_BLANK, 0, true, true, false};
  uint32_t words[16];
  uint32_t crc = 0xFFFFFFFF, stored = 0;
  bool magic = false;
  uint8_t version = 0xFF;
  for (size_t at = 0; at < STORED; at += sizeof(words)) {
    const size_t n = STORED - at < sizeof(words) ? STORED - at : sizeof(words);
    if (!hal::store::read(OFFSET[i] + at, words, n)) return {CLOUD_BAD, 0, false, false, false};
    const uint8_t *b = reinterpret_cast<const uint8_t *>(words);
    for (size_t k = 0; k < n; k++)
      if (b[k] != 0xFF) c.blank = false;
    if (!at) {
      magic = !memcmp(b, "MSBC", 4);
      version = b[4];
    }
    // generation and crc are the record's last two words.
    const size_t end = offsetof(CloudRecord, crc);
    if (at <= offsetof(CloudRecord, generation) && offsetof(CloudRecord, generation) < at + n)
      memcpy(&c.generation, b + offsetof(CloudRecord, generation) - at, 4);
    if (at <= end && end < at + n) memcpy(&stored, b + end - at, 4);
    crc = crcMore(crc, b, at + n <= end ? n : end > at ? end - at : 0);
  }
  if (!magic) return c;
  c.state = version == CLOUD_VERSION && ~crc == stored ? CLOUD_VALID : CLOUD_BAD;
  // An erased version byte is no version: a record write of earlier firmware that was cut after the magic. Nor does the
  // generation tell: it is erased in every copy whose write was cut before it.
  c.newer = version != CLOUD_VERSION && version != 0xFF;
  return c;
}

void fresh(CloudRecord &r) {
  memset(&r, 0, sizeof(r));
  memcpy(r.magic, "MSBC", 4);
  r.version = CLOUD_VERSION;
}

// Which copy is in force: -1 none.
int inForce(const Copy c[2]) {
  int use = -1;
  for (int i = 0; i < 2; i++)
    if (c[i].state == CLOUD_VALID && (use < 0 || c[i].generation > c[use].generation)) use = i;
  return use;
}

// The check sum of a link part.
uint32_t linkCrc(const CloudLinking &l) {
  return configCrcBytes(reinterpret_cast<const uint8_t *>(&l), offsetof(CloudLinking, crc));
}

// The link part of copy `from` (-1: all zero bytes), read in pieces so that none stands on the stack: its check sum fits.
// With to >= 0 it is written to that copy on the way, with the sum of an all zero part where from is -1.
bool linkPieces(int from, int to) {
  uint32_t words[16];
  uint32_t crc = 0xFFFFFFFF, stored = 0;
  for (size_t at = 0; at < sizeof(CloudLinking); at += sizeof(words)) {
    const size_t n = sizeof(CloudLinking) - at < sizeof(words) ? sizeof(CloudLinking) - at : sizeof(words);
    memset(words, 0, sizeof(words));
    if (from >= 0 && !hal::store::read(OFFSET[from] + LINK_AT + at, words, n)) return false;
    uint8_t *b = reinterpret_cast<uint8_t *>(words);
    const size_t end = offsetof(CloudLinking, crc);  // the last word, in the last piece
    crc = crcMore(crc, b, at + n <= end ? n : end - at);
    if (at + n > end) {
      if (from >= 0) {
        memcpy(&stored, b + end - at, 4);
      } else {
        stored = ~crc;
        memcpy(b + end - at, &stored, 4);
      }
    }
    if (to >= 0 && !hal::store::write(OFFSET[to] + LINK_AT + at, words, n)) return false;
  }
  return ~crc == stored;
}

// Copy i holds a waiting link line that can be read.
bool linkStored(int i) {
  uint32_t head[2];  // magic, version and flags
  return hal::store::read(OFFSET[i], head, sizeof(head)) &&
         (reinterpret_cast<const uint8_t *>(head)[offsetof(CloudRecord, flags)] & CLOUD_F_TOKEN) && linkPieces(i, -1);
}

// A block stands there, one that says the name was dropped included (all zero id).
bool identStored(const CloudIdent &i) { return !memcmp(i.magic, "MSBI", 4); }

uint32_t identCrc(const CloudIdent &i) {
  return configCrcBytes(reinterpret_cast<const uint8_t *>(&i), offsetof(CloudIdent, crc));
}

// The login name block of copy i: false, and ident all zero, where there is none.
bool identRead(int i, CloudIdent &ident) {
  if (hal::store::read(OFFSET[i] + IDENT_AT, reinterpret_cast<uint32_t *>(&ident), sizeof(ident)) &&
      identStored(ident) && identCrc(ident) == ident.crc)
    return true;
  memset(&ident, 0, sizeof(ident));
  return false;
}

// The block in force: the one of the copy in force (use), else the other valid copy's.
void identOf(const Copy c[2], int use, CloudIdent &ident) {
  memset(&ident, 0, sizeof(ident));
  if (use < 0 || identRead(use, ident)) return;
  if (c[1 - use].state == CLOUD_VALID) identRead(1 - use, ident);
}

// The value that stands for a secret in the block; never 0, which is an empty place.
uint32_t secretCheck(const uint8_t secret[32]) {
  const uint32_t crc = configCrcBytes(secret, 32);
  return crc ? crc : 1;
}
// Takes a copy's magic away before it is erased, by programming zeros over it. An erase only turns 0 bits into 1: one
// that is cut short could leave the magic whole and the version byte changed, which reads as another firmware's record
// and switches the link off although the other copy is whole.
bool unmark(int i) {
  const uint32_t none = 0;
  return hal::store::write(OFFSET[i], &none, sizeof(none));
}
}  // namespace

bool cloudIdentPresent(const CloudIdent &ident) {
  static const uint8_t none[CLOUD_ID_BYTES] = {};
  return identStored(ident) && memcmp(ident.id, none, sizeof(none));
}

void cloudIdentMake(CloudIdent &ident, const uint8_t id[CLOUD_ID_BYTES]) {
  memset(&ident, 0, sizeof(ident));
  memcpy(ident.magic, "MSBI", 4);
  memcpy(ident.id, id, CLOUD_ID_BYTES);
}

bool cloudIdentOwns(const CloudIdent &ident, const uint8_t secret[32]) {
  if (!cloudIdentPresent(ident)) return false;
  const uint32_t check = secretCheck(secret);
  return ident.check[0] == check || ident.check[1] == check || ident.check[2] == check;
}

void cloudIdentAdd(CloudIdent &ident, const CloudRecord &r, const CloudLinking *l, const uint8_t made[32]) {
  const uint8_t *live[3] = {r.flags & CLOUD_F_SECRET ? r.secret : nullptr,
                            r.flags & CLOUD_F_PENDING ? r.pending : nullptr, l ? l->secret : nullptr};
  uint32_t check[3] = {secretCheck(made), 0, 0};
  size_t n = 1;
  for (const uint8_t *secret : live)
    if (secret && n < 3 && secretCheck(secret) != check[0] && cloudIdentOwns(ident, secret))
      check[n++] = secretCheck(secret);
  memcpy(ident.check, check, sizeof(ident.check));
}

CloudStored cloudPrefsLoad(CloudRecord &r, CloudLinking *link, CloudIdent *ident) {
  fresh(r);
  if (link) memset(link, 0, sizeof(*link));
  if (ident) memset(ident, 0, sizeof(*ident));
  if (!vaultChipOk()) return CLOUD_BAD;
  const Copy c[2] = {look(0), look(1)};
  const int use = inForce(c);
  if (c[0].newer || c[1].newer) return CLOUD_BAD;
  if (use < 0) return c[0].state == CLOUD_BLANK && c[1].state == CLOUD_BLANK ? CLOUD_BLANK : CLOUD_BAD;
  if (!hal::store::read(OFFSET[use], reinterpret_cast<uint32_t *>(&r), sizeof(r))) {
    fresh(r);
    return CLOUD_BAD;
  }
  // The part behind the record counts only when the record says so and its own check sum fits.
  bool token = (r.flags & CLOUD_F_TOKEN) && linkPieces(use, -1);
  if (token && link)
    token = hal::store::read(OFFSET[use] + LINK_AT, reinterpret_cast<uint32_t *>(link), sizeof(*link));
  if (!token) {
    r.flags &= ~(CLOUD_F_TOKEN | CLOUD_F_NEXT);
    if (link) memset(link, 0, sizeof(*link));
  }
  if (ident) identOf(c, use, *ident);
  return CLOUD_VALID;
}

bool cloudPrefsSave(CloudRecord &r, CloudLinking *link, CloudIdent *ident) {
  if (!vaultChipOk() || stopped || flashWriteActive()) return false;
  const Copy c[2] = {look(0), look(1)};
  const int use = inForce(c);
  const int to = use == 0 ? 1 : 0;
  // A waiting line the caller does not hold is taken over from the copy in force.
  if (!link && (r.flags & CLOUD_F_TOKEN) && (use < 0 || !linkStored(use))) r.flags &= ~CLOUD_F_TOKEN;
  if (!(r.flags & CLOUD_F_TOKEN)) r.flags &= ~CLOUD_F_NEXT;
  memcpy(r.magic, "MSBC", 4);
  r.version = CLOUD_VERSION;
  memset(r.zero, 0, sizeof(r.zero));
  r.generation = use < 0 ? 1 : c[use].generation + 1;
  r.crc = configCrcBytes(reinterpret_cast<const uint8_t *>(&r), offsetof(CloudRecord, crc));
  // Read before the erase: the block may stand in the copy that is written over.
  CloudIdent name;
  if (ident) name = *ident;
  else identOf(c, use, name);
  if (identStored(name)) name.crc = identCrc(name);
  if (!unmark(to) || !hal::store::erase(OFFSET[to])) return false;
  // The link part and the login name first and the record last: a copy whose write was cut short is not in force.
  // Of the record its magic comes last and its second word (the version) before that: a copy with the magic has both.
  if (link && (r.flags & CLOUD_F_TOKEN)) {
    link->crc = linkCrc(*link);
    if (!hal::store::write(OFFSET[to] + LINK_AT, reinterpret_cast<const uint32_t *>(link), sizeof(*link))) return false;
  } else if (!linkPieces(r.flags & CLOUD_F_TOKEN ? use : -1, to)) {
    // No token waits: nothing of an earlier one is written.
    return false;
  }
  if (identStored(name) &&
      !hal::store::write(OFFSET[to] + IDENT_AT, reinterpret_cast<const uint32_t *>(&name), sizeof(name)))
    return false;
  const uint32_t *record = reinterpret_cast<const uint32_t *>(&r);
  if (!hal::store::write(OFFSET[to] + 8, record + 2, sizeof(r) - 8) ||
      !hal::store::write(OFFSET[to] + 4, record + 1, 4) || !hal::store::write(OFFSET[to], record, 4))
    return false;
  const Copy written = look(to);
  if (written.state != CLOUD_VALID || written.generation != r.generation) return false;
  if ((r.flags & CLOUD_F_TOKEN) && !linkPieces(to, -1)) return false;
  CloudIdent back;
  if (identStored(name) && (!identRead(to, back) || memcmp(&back, &name, sizeof(name)))) return false;
  bool on = false, belongs = false;
  cloudBitsGet(on, belongs);
  return belongs || cloudBitsSet(on, true);
}

bool cloudPrefsErase() {
  if (!vaultChipOk()) return true;  // such a chip has no sector of ours
  // The factory reset stops the writes first and erases also while an upload holds them, as onlinePrefsErase() does.
  if (flashWriteActive() && !stopped) return false;
  bool all = true;
  for (int i = 0; i < 2; i++) {
    const Copy c = look(i);
    if (!c.readable) all = false;
    else if (!c.blank) {
      unmark(i);  // the erase is made whether or not that worked
      if (!hal::store::erase(OFFSET[i])) all = false;
    }
  }
  return all;
}

void cloudPrefsStop() { stopped = true; }
void cloudPrefsAllow() { stopped = false; }

void cloudForgetSecrets(CloudRecord &r) {
  r.flags &= ~(CLOUD_F_SECRET | CLOUD_F_PENDING | CLOUD_F_LINKED | CLOUD_F_TOKEN | CLOUD_F_NEXT);
  memset(r.secret, 0, sizeof(r.secret));
  memset(r.pending, 0, sizeof(r.pending));
  memset(r.account, 0, sizeof(r.account));
  memset(r.ssid, 0, sizeof(r.ssid));
}

void cloudPrefsBoot() {
  bool on = false, belongs = false;
  cloudBitsGet(on, belongs);
  if (belongs) return;
  std::unique_ptr<CloudRecord> r(new (std::nothrow) CloudRecord);
  if (!r || cloudPrefsLoad(*r) != CLOUD_VALID) return;
  if (r->flags & CLOUD_F_OWN) {
    cloudForgetSecrets(*r);
    // A reset drops the login name too, as the erase of a public record does. A block with an all zero id says so:
    // without one, a cut between the two saves would let the other copy's name be taken again.
    static const uint8_t noId[CLOUD_ID_BYTES] = {};
    CloudIdent none;
    cloudIdentMake(none, noId);
    if (cloudPrefsSave(*r, nullptr, &none)) cloudPrefsSave(*r, nullptr, &none);  // twice: neither copy keeps a secret
  } else {
    cloudPrefsErase();
  }
}

bool cloudCheckNetwork(CloudRecord &r) {
  static_assert(sizeof(r.ssid) == sizeof(cfg.wifi_ssid), "the network name of the settings");
  if (!(r.flags & (CLOUD_F_SECRET | CLOUD_F_PENDING | CLOUD_F_TOKEN))) return false;
  if (!memcmp(r.ssid, cfg.wifi_ssid, sizeof(r.ssid))) return false;
  std::unique_ptr<CloudRecord> ended(new (std::nothrow) CloudRecord(r));
  if (!ended) return true;
  cloudForgetSecrets(*ended);
  ended->flags |= CLOUD_F_NETCHANGED;
  if (cloudPrefsSave(*ended) && cloudPrefsSave(*ended)) r = *ended;
  return true;
}
