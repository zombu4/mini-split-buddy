// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of the cloud link's stored record (src/cloudprefs.cpp), its two bits in the record of the update
// switches (src/onlineprefs.cpp) and the factory reset (src/boot.cpp): two copies, damage, older firmware's saves and
// resets, the change of the Wi-Fi network name; and that no other sector changes.
#include <Arduino.h>
#include <memory>
#include <string>
#include "boot.h"
#include "cloudprefs.h"
#include "config.h"
#include "onlineprefs.h"
#include "hal/store.h"
#include "hal/wallclock.h"
#include "vault_test.h"

uint32_t fake_ms = 1000;
EspStub ESP;
BootMode gBootMode = BOOT_NORMAL;

static bool flashing = false;
bool flashWriteActive() { return flashing; }
bool onlineActive() { return false; }

static const uint32_t COPY_A = 0x3F9000, COPY_B = 0x3FA000, SWITCHES = 0x3F8000;

static void fresh() {
  blank();
  flashing = false;
  cloudPrefsAllow();
  configHoldWrites(false);
  configDefaults(cfg);
  strcpy(cfg.wifi_ssid, "home");
  strcpy(cfg.wifi_pass, "password1");
}

// A record with both secrets, a linked account and the stored network name, on an own server or the public one.
static CloudRecord linked(bool own) {
  CloudRecord r;
  cloudPrefsLoad(r);
  r.flags = CLOUD_F_SECRET | CLOUD_F_PENDING | CLOUD_F_LINKED | (own ? CLOUD_F_OWN : 0);
  if (own) {
    strcpy(r.server, "own.example.invalid");
    r.brokerPort = 8883;
    r.enrolPort = 8884;
    r.keyLen[0] = 91;
    memset(r.key[0], 0x42, 91);
  }
  memset(r.secret, 0x11, sizeof(r.secret));
  memset(r.pending, 0x22, sizeof(r.pending));
  strcpy(r.account, "owner");
  memcpy(r.ssid, cfg.wifi_ssid, sizeof(r.ssid));
  return r;
}

static CloudRecord loaded(CloudStored want, const char *what) {
  CloudRecord r;
  expect(cloudPrefsLoad(r) == want, what);
  return r;
}

static bool noSecret(const CloudRecord &r) {
  static const uint8_t zero[32] = {0};
  return !(r.flags & (CLOUD_F_SECRET | CLOUD_F_PENDING | CLOUD_F_LINKED)) && !memcmp(r.secret, zero, 32) &&
         !memcmp(r.pending, zero, 32) && !r.account[0];
}

// No byte of either copy holds a run of the secrets.
static bool secretGone() {
  for (uint32_t base : {COPY_A, COPY_B})
    for (uint32_t i = 0; i + 8 <= 4096; i++)
      if (!memcmp(at(base + i), "\x11\x11\x11\x11\x11\x11\x11\x11", 8) ||
          !memcmp(at(base + i), "\x22\x22\x22\x22\x22\x22\x22\x22", 8))
        return false;
  return true;
}

static bool othersUntouched() { return untouched(0, SWITCHES) && untouched(COPY_B + 4096, FAKE_FLASH_SIZE); }

static void copies() {
  fresh();
  CloudRecord r = loaded(CLOUD_BLANK, "a blank chip holds no record");
  expect(!r.flags && r.version == CLOUD_VERSION, "a new record names the public server");
  r = linked(false);
  expect(cloudPrefsSave(r) && r.generation == 1, "the first save");
  const Bytes first = sector(COPY_A);
  expect(cloudPrefsSave(r) && r.generation == 2 && sector(COPY_A) == first, "the second save takes the other copy");
  expect(cloudPrefsSave(r) && r.generation == 3 && sector(COPY_A) != first, "and the third the first again");
  expect(loaded(CLOUD_VALID, "the record is read back").generation == 3, "the higher generation is in force");
  at(COPY_A)[40] ^= 1;
  expect(loaded(CLOUD_VALID, "a damaged copy").generation == 2, "the other copy is in force");
  at(COPY_B)[40] ^= 1;
  loaded(CLOUD_BAD, "both copies damaged");
  fresh();
  r = linked(false);
  cloudPrefsSave(r);
  at(COPY_A)[4] = CLOUD_VERSION + 1;
  loaded(CLOUD_BAD, "an unknown version");
  bool on = false, belongs = false;
  expect(cloudBitsGet(on, belongs) && belongs && !on, "a written record is marked as belonging to these settings");
  expect(othersUntouched() && untouched(0x3FB000, 0x400000), "no other sector");
  // Earlier firmware writes a record in one piece from its start: cut anywhere, the other copy stays in force.
  for (size_t kept : {4, 8, 200, 392, 396}) {
    fresh();
    r = linked(false);
    cloudPrefsSave(r);
    cloudPrefsSave(r);
    memset(at(COPY_B) + kept, 0xFF, 4096 - kept);
    expect(loaded(CLOUD_VALID, "a record write cut short").generation == 1, "the former record");
    expect(cloudPrefsSave(r) && r.generation == 2, "and the next save writes over the cut one");
  }
  // The first save ever, cut at each of its writes: a blank record or the whole one, never one that cannot be used.
  for (long cut = 1; cut <= 13; cut++) {  // 10 of the record, 2 of the switches; 13: none
    fresh();
    r = linked(false);
    fakeFlash.opsLeft = cut;
    cloudPrefsSave(r);
    fakeFlash.opsLeft = -1;
    CloudRecord now;
    const CloudStored stored = cloudPrefsLoad(now);
    expect(stored != CLOUD_BAD, "no dead record after a cut first save");
  }
}

static void refusals() {
  fresh();
  CloudRecord r = linked(false);
  flashing = true;
  expect(!cloudPrefsSave(r) && !cloudPrefsErase(), "nothing while an update is written");
  flashing = false;
  fakeFlash.realSize = 0x100000;
  expect(!cloudPrefsSave(r), "nothing on a chip the image was not built for");
  loaded(CLOUD_BAD, "and no server from it");
  expect(!fakeFlash.writes && !fakeFlash.erases, "the flash was not touched");
  fakeFlash.realSize = FAKE_FLASH_SIZE;
  fakeFlash.writeFails = true;
  expect(!cloudPrefsSave(r), "a failed write is reported");
}

static void reset() {
  fresh();
  CloudRecord r = linked(true);
  cloudPrefsSave(r);
  cloudPrefsSave(r);
  cloudBitsSet(true, true);
  expect(factoryReset(), "the factory reset");
  expect(sector(COPY_A) == Bytes(4096, 0xFF) && sector(COPY_B) == Bytes(4096, 0xFF), "both copies erased");
  const int writes = fakeFlash.writes;
  expect(!cloudPrefsSave(r) && fakeFlash.writes == writes, "nothing is written after a factory reset");
  fresh();
  r = linked(false);
  cloudPrefsSave(r);
  flashing = true;  // an upload holds the flash: the reset still erases
  expect(factoryReset() && sector(COPY_A) == Bytes(4096, 0xFF), "erased during an upload");
  fresh();
  r = linked(false);
  cloudPrefsSave(r);
  fakeFlash.eraseFailSector = COPY_A / 4096;
  expect(!factoryReset(), "a copy that stays is reported");
}

// The record of the update switches as release 2.4.2 writes it: without bits 16 and 32.
static void savedByOldFirmware() {
  uint8_t r[16];
  memcpy(r, at(SWITCHES), sizeof(r));
  r[5] &= 15;
  const uint32_t crc = configCrcBytes(r, 12);
  memcpy(r + 12, &crc, 4);
  memcpy(at(SWITCHES), r, sizeof(r));
}

static void bits() {
  fresh();
  bool on = true, belongs = true;
  expect(cloudBitsGet(on, belongs) && !on && !belongs, "no record: both off");
  expect(cloudBitsSet(true, true) && cloudBitsGet(on, belongs) && on && belongs, "both set");
  OnlinePrefs p;
  p.daily = false;
  expect(onlinePrefsSave(p) && cloudBitsGet(on, belongs) && on && belongs && !onlinePrefsLoad().daily,
         "a save of the switches keeps them");
  expect(cloudBitsSet(false, true) && cloudBitsGet(on, belongs) && !on && belongs && !onlinePrefsLoad().daily,
         "and the switches stay when a bit changes");

  for (bool own : {false, true}) {
    fresh();
    CloudRecord r = linked(own);
    cloudPrefsSave(r);
    cloudPrefsSave(r);
    cloudBitsSet(true, true);
    savedByOldFirmware();
    cloudPrefsBoot();
    CloudRecord after = loaded(own ? CLOUD_VALID : CLOUD_BLANK, "after older firmware saved the switches");
    expect(noSecret(after) && secretGone(), "no secret, account or link is left");
    if (own)
      expect((after.flags & CLOUD_F_OWN) && !strcmp(after.server, "own.example.invalid") && after.keyLen[0] == 91 &&
                 after.key[0][0] == 0x42,
             "an own server keeps its server");
  }
  fresh();
  CloudRecord r = linked(false);
  cloudPrefsSave(r);
  cloudPrefsBoot();
  expect(!noSecret(loaded(CLOUD_VALID, "a record that belongs")), "stays as it is at boot");
}

static void network() {
  fresh();
  CloudRecord r = linked(false);
  cloudPrefsSave(r);
  const int writes = fakeFlash.writes;
  expect(!cloudCheckNetwork(r) && fakeFlash.writes == writes, "the same network: nothing");
  strcpy(cfg.wifi_pass, "another password");
  cfg.static_ip = !cfg.static_ip;
  expect(!cloudCheckNetwork(r), "a changed password or address keeps the link");
  for (const char *name : {"homf", "Home"}) {
    fresh();
    r = linked(true);
    cloudPrefsSave(r);
    cloudPrefsSave(r);
    memset(cfg.wifi_ssid, 0, sizeof(cfg.wifi_ssid));
    strcpy(cfg.wifi_ssid, name);
    expect(cloudCheckNetwork(r), "another name ends the link");
    expect(noSecret(r) && (r.flags & CLOUD_F_NETCHANGED) && (r.flags & CLOUD_F_OWN), "secrets gone, server kept");
    const CloudRecord after = loaded(CLOUD_VALID, "written");
    expect(noSecret(after) && secretGone() && !strcmp(after.server, "own.example.invalid") && after.keyLen[0] == 91,
           "both copies without a secret, the own server and its key kept");
    expect(!cloudCheckNetwork(r), "once");
  }
  // A write that fails: the caller still hears of the change, and the next call writes.
  fresh();
  r = linked(false);
  cloudPrefsSave(r);
  strcpy(cfg.wifi_ssid, "cafe");
  flashing = true;
  expect(cloudCheckNetwork(r) && !noSecret(r), "not written yet");
  flashing = false;
  expect(cloudCheckNetwork(r) && noSecret(r), "written the next time");
  // Release 2.1.0 writes settings and neither this record nor the update switches.
  fresh();
  r = linked(false);
  cloudPrefsSave(r);
  cloudBitsSet(true, true);
  configDefaults(cfg);
  strcpy(cfg.wifi_ssid, "new owner");
  cloudPrefsBoot();
  CloudRecord now = loaded(CLOUD_VALID, "the record of before");
  expect(cloudCheckNetwork(now) && noSecret(now) && secretGone(), "no secret left after the check");
  expect(othersUntouched(), "no other sector");
}

// The part behind the record's 400 bytes: a waiting link line's token and, for another server, that server.
static void linkPart() {
  fresh();
  CloudRecord r = linked(false);
  expect(sizeof(CloudRecord) == 400, "the record of earlier firmware");
  r.flags |= CLOUD_F_TOKEN | CLOUD_F_NEXT;
  CloudLinking l;
  memset(&l, 0, sizeof(l));
  memset(l.token, 0x33, sizeof(l.token));
  l.flags = CLOUD_L_OWN;
  strcpy(l.server, "next.example.invalid");
  memset(l.secret, 0x44, sizeof(l.secret));
  expect(cloudPrefsSave(r, &l), "saved with a waiting line");
  CloudLinking got;
  CloudRecord back;
  expect(cloudPrefsLoad(back, &got) == CLOUD_VALID && (back.flags & CLOUD_F_TOKEN) && (back.flags & CLOUD_F_NEXT) &&
             got.token[15] == 0x33 && !strcmp(got.server, "next.example.invalid") && got.secret[31] == 0x44,
         "the line is read back");
  // A save without the part takes the stored one along.
  strcpy(back.account, "other");
  expect(cloudPrefsSave(back) && (back.flags & CLOUD_F_NEXT), "saved by one who does not hold the line");
  memset(&got, 0, sizeof(got));
  expect(cloudPrefsLoad(back, &got) == CLOUD_VALID && back.generation == 2 && !strcmp(back.account, "other") &&
             (back.flags & CLOUD_F_TOKEN) && got.token[15] == 0x33 && got.secret[31] == 0x44 &&
             !strcmp(got.server, "next.example.invalid"),
         "and the line is still there");
  // A failed write leaves the copy in force as it was.
  fakeFlash.writeFails = true;
  expect(!cloudPrefsSave(back), "a failed write");
  fakeFlash.writeFails = false;
  expect(loaded(CLOUD_VALID, "after it").generation == 2, "the former copy");
  // A record as earlier firmware wrote it: erased flash behind byte 400.
  memset(at(COPY_B) + 400, 0xFF, sizeof(CloudLinking));
  back = loaded(CLOUD_VALID, "the record itself is still good");
  cloudPrefsLoad(back, &got);
  expect(!(back.flags & (CLOUD_F_TOKEN | CLOUD_F_NEXT)) && !got.token[0] && !got.server[0] &&
             (back.flags & CLOUD_F_SECRET) && !strcmp(back.account, "other"),
         "the part reads as empty, the link is kept");
  // A token flag with no part to go with it is not written.
  back.flags |= CLOUD_F_TOKEN | CLOUD_F_NEXT;
  expect(cloudPrefsSave(back) && !(back.flags & (CLOUD_F_TOKEN | CLOUD_F_NEXT)), "no line to take along");
  // Dropped secrets take the line with them, and so does another Wi-Fi network name.
  cloudForgetSecrets(r);
  expect(!(r.flags & (CLOUD_F_TOKEN | CLOUD_F_NEXT)), "forgotten with the rest");
  fresh();
  r = linked(false);
  r.flags = CLOUD_F_TOKEN | CLOUD_F_NEXT;
  memset(r.secret, 0, sizeof(r.secret));
  memset(r.pending, 0, sizeof(r.pending));
  r.account[0] = 0;
  cloudPrefsSave(r, &l);
  strcpy(cfg.wifi_ssid, "cafe");
  expect(cloudCheckNetwork(r) && !(r.flags & CLOUD_F_TOKEN) && (r.flags & CLOUD_F_NETCHANGED),
         "a waiting line ends with the network name");
  for (uint32_t base : {COPY_A, COPY_B}) expect(!at(base)[400] && !at(base)[415], "no token in either copy");
  // A save without a waiting line writes nothing of an earlier one.
  fresh();
  r = linked(false);
  cloudPrefsSave(r, &l);
  expect(!at(COPY_A)[400] && !at(COPY_A)[415], "no token without its flag");
  expect(othersUntouched(), "no other sector");
}

// The random login name behind the link part (byte 708), and which secrets it says are its own.
static const size_t IDENT_AT = 708;

static CloudIdent named(const CloudRecord &r) {
  uint8_t id[CLOUD_ID_BYTES];
  memset(id, 0x5a, sizeof(id));
  CloudIdent i;
  cloudIdentMake(i, id);
  cloudIdentAdd(i, r, nullptr, r.pending);
  return i;
}

static CloudIdent nameLoaded() {
  CloudRecord r;
  CloudIdent i;
  cloudPrefsLoad(r, nullptr, &i);
  return i;
}

static bool sameName(const CloudIdent &a, const CloudIdent &b) {
  return cloudIdentPresent(a) && cloudIdentPresent(b) && !memcmp(a.id, b.id, sizeof(a.id)) &&
         !memcmp(a.check, b.check, sizeof(a.check));
}

static void identBlock() {
  fresh();
  CloudRecord r = linked(false);
  CloudIdent i = named(r);
  expect(cloudIdentOwns(i, r.pending) && !cloudIdentOwns(i, r.secret), "the secret made under the id is its own");
  expect(cloudPrefsSave(r, nullptr, &i), "saved with the block");
  expect(!memcmp(at(COPY_A) + IDENT_AT, "MSBI", 4) && sameName(nameLoaded(), i), "read back from byte 708");
  expect(cloudPrefsSave(r) && sameName(nameLoaded(), i) && !memcmp(at(COPY_B) + IDENT_AT, "MSBI", 4),
         "a save without it carries it into the other copy");

  // The record's and the link part's bytes are where they were, whatever the block holds.
  fresh();
  r = linked(false);
  CloudIdent none = {};
  cloudPrefsSave(r, nullptr, &none);
  const Bytes without = sector(COPY_A);
  expect(Bytes(without.begin() + IDENT_AT, without.end()) == Bytes(4096 - IDENT_AT, 0xFF) &&
             !cloudIdentPresent(nameLoaded()),
         "a record of earlier firmware: erased flash, no block");
  fresh();
  r = linked(false);
  i = named(r);
  cloudPrefsSave(r, nullptr, &i);
  expect(!memcmp(at(COPY_A), without.data(), IDENT_AT), "record and link part as without the block");

  // A block whose check sum does not fit is not there; the other valid copy's is taken.
  cloudPrefsSave(r);
  at(COPY_B)[IDENT_AT + 5] ^= 1;
  expect(loaded(CLOUD_VALID, "the record is still good").generation == 2 && sameName(nameLoaded(), i),
         "damaged block in force: the other copy's");
  at(COPY_A)[IDENT_AT + 5] ^= 1;
  expect(loaded(CLOUD_VALID, "and with both damaged").generation == 2 && !cloudIdentPresent(nameLoaded()), "no block");

  // Earlier firmware saves once after a downgrade: its copy has no block, the other one still has.
  fresh();
  r = linked(false);
  i = named(r);
  cloudPrefsSave(r, nullptr, &i);
  cloudPrefsSave(r, nullptr, &none);
  expect(!memcmp(at(COPY_B) + IDENT_AT, "\xff\xff\xff\xff", 4) && sameName(nameLoaded(), i),
         "after one save of earlier firmware the id is still read");
  expect(cloudPrefsSave(r) && sameName(nameLoaded(), i) && !memcmp(at(COPY_A) + IDENT_AT, "MSBI", 4),
         "and the next save carries it");

  // Power lost at every erase and write of a save: the copy in force keeps record and block together. A cut erase
  // either leaves half of the sector, or raises one bit of the version byte and leaves the magic.
  for (long raised : {-1L, 4L})
  for (long cut = 1; cut <= 12; cut++) {  // magic taken, erase, 5 link part, name, 3 record; 12: none
    fresh();
    fakeFlash.cutEraseByte = raised;
    r = linked(false);
    i = named(r);
    cloudPrefsSave(r, nullptr, &i);
    cloudPrefsSave(r, nullptr, &i);
    CloudRecord next = r;
    strcpy(next.account, "later");
    CloudIdent other = i;
    other.id[0] ^= 1;
    fakeFlash.opsLeft = cut;
    const bool saved = cloudPrefsSave(next, nullptr, &other);
    fakeFlash.opsLeft = -1;
    CloudRecord now;
    CloudIdent got;
    expect(cloudPrefsLoad(now, nullptr, &got) == CLOUD_VALID && cloudIdentPresent(got), "a record and a block");
    const bool isNew = !strcmp(now.account, "later");
    expect(sameName(got, isNew ? other : i) && saved == isNew && saved == (cut == 12), "both former or both new");
    expect(cloudPrefsSave(now) && loaded(CLOUD_VALID, "after the next save").generation >= 3, "the next save works");
  }

  // The same for the erase of both copies: no cut leaves a record that reads as another firmware's.
  for (long cut = 1; cut <= 5; cut++) {  // magic taken and erase, twice; 5: none
    fresh();
    fakeFlash.cutEraseByte = 4;
    r = linked(false);
    cloudPrefsSave(r);
    cloudPrefsSave(r);
    fakeFlash.opsLeft = cut;
    const bool erased = cloudPrefsErase();
    fakeFlash.opsLeft = -1;
    CloudRecord now;
    expect(cloudPrefsLoad(now) != CLOUD_BAD && erased == (cut == 5), "a cut erase of both leaves no dead record");
    expect(cloudPrefsErase() && cloudPrefsLoad(now) == CLOUD_BLANK, "and the next one finishes");
  }

  // The three places hold the secrets that are alive: record, pending, line for another server.
  fresh();
  r = linked(false);
  i = named(r);  // made: pending
  CloudLinking l;
  memset(&l, 0, sizeof(l));
  memset(l.secret, 0x44, sizeof(l.secret));
  cloudIdentAdd(i, r, &l, l.secret);
  expect(cloudIdentOwns(i, l.secret) && cloudIdentOwns(i, r.pending) && !cloudIdentOwns(i, r.secret),
         "the pending one stays beside the line's");
  memcpy(r.secret, r.pending, sizeof(r.secret));
  memset(r.pending, 0x55, sizeof(r.pending));
  cloudIdentAdd(i, r, nullptr, r.pending);
  expect(cloudIdentOwns(i, r.secret) && cloudIdentOwns(i, r.pending) && !cloudIdentOwns(i, l.secret),
         "a promoted secret keeps its value, a dead one gives up its place");

  // Erase and factory reset take the block with the record.
  fresh();
  r = linked(false);
  i = named(r);
  cloudPrefsSave(r, nullptr, &i);
  cloudPrefsSave(r);
  expect(cloudPrefsErase() && !cloudIdentPresent(nameLoaded()), "erased");
  fresh();
  r = linked(false);
  i = named(r);
  cloudPrefsSave(r, nullptr, &i);
  expect(factoryReset() && sector(COPY_A) == Bytes(4096, 0xFF) && sector(COPY_B) == Bytes(4096, 0xFF),
         "a factory reset erases it");

  // A reset of older firmware, seen at boot, drops it also where an own server keeps its record.
  fresh();
  r = linked(true);
  i = named(r);
  cloudPrefsSave(r, nullptr, &i);
  cloudPrefsSave(r);
  cloudBitsSet(true, true);
  savedByOldFirmware();
  cloudPrefsBoot();
  expect(loaded(CLOUD_VALID, "own server").flags & CLOUD_F_OWN, "the server stays");
  expect(!cloudIdentPresent(nameLoaded()), "the login name is gone");
  expect(othersUntouched(), "no other sector");

  // Power lost between the two saves of that reset: the first one's copy is in force, the other one still holds the
  // name. Bit 32 is set by then, so no later boot writes again.
  fresh();
  r = linked(true);
  i = named(r);
  cloudPrefsSave(r, nullptr, &i);
  cloudPrefsSave(r, nullptr, &i);
  cloudBitsSet(true, true);
  savedByOldFirmware();
  const Bytes former = sector(COPY_B);
  cloudPrefsBoot();
  memcpy(at(COPY_B), former.data(), former.size());
  CloudRecord between = loaded(CLOUD_VALID, "between the two saves");
  expect(noSecret(between) && !cloudIdentPresent(nameLoaded()), "the dropped name stays dropped");
  expect(cloudPrefsSave(between) && !cloudIdentPresent(nameLoaded()), "and after the next save");

  // That reset cut at each of its erases and writes: the name never comes back from the other copy.
  for (long cut = 1; cut <= 30; cut++) {
    fresh();
    r = linked(true);
    i = named(r);
    cloudPrefsSave(r, nullptr, &i);
    cloudPrefsSave(r, nullptr, &i);
    cloudBitsSet(true, true);
    savedByOldFirmware();
    fakeFlash.opsLeft = cut;
    cloudPrefsBoot();
    fakeFlash.opsLeft = -1;
    cloudPrefsBoot();  // the next start
    CloudRecord now = loaded(CLOUD_VALID, "own server after a cut reset");
    expect(noSecret(now) && !cloudIdentPresent(nameLoaded()), "no secret and no name");
    expect(cloudPrefsSave(now) && !cloudIdentPresent(nameLoaded()), "nor after the next save");
  }
}

int main() {
  linkPart();
  identBlock();
  copies();
  refusals();
  reset();
  bits();
  network();
  printf("cloud record: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
