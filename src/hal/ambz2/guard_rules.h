// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// guard_rules.h - what the boot guard records and decides (flash access: slot_image.h). No hardware calls, so that
// the host tests run every rule, also with the power cut after each flash operation.
//
// The record is kept in two copies with a sequence number (0x1D3000 and 0x1D4000); the copy that holds the newest
// record is never the one erased. An image is confirmed when its serial number is the confirmed one, which needs
// nothing from the uploader: a lost record only starts a new trial.
//   on trial:  not confirmed, the other slot valid (the rollback target), its serial not the rolled-back one.
//              Settings are not written, the image restarts itself if it is not confirmed in time, and at the fourth
//              start it is rolled back.
//   kept:      ten starts in a row that did not reach 60 seconds roll it back too (deliberate restarts clear them; a
//              start by power-on is not counted, so that a flickering supply takes no good image back).
// A rollback checks the whole target first, then clears the type byte of the running image, which needs no erase.
#pragma once
#include "bootstate.h"
#include "slot_image.h"

namespace ambz2ota {
static const uint32_t GUARD_A = 0x1D3000, GUARD_B = 0x1D4000, BOOT_STATE = 0x1D2000;
static const uint32_t GUARD_MAGIC = 0x6D736247, GUARD_VERSION = 1;
static const uint32_t TRIAL_BOOTS = 3, FAILED_STARTS = 10;
static const uint32_t CONFIRM_MS = 600000, TRIAL_RESTART_MS = 600000, RAN_MS = 60000, JOIN_GRACE_MS = 120000;

// A release that changes this layout or GUARD_VERSION ships only after a kept release that reads the new one.
struct GuardRecord {
  uint32_t magic, version, seq;
  uint32_t confirmed;   // serial of the last image that proved itself
  uint32_t trial;       // serial the counters below belong to
  uint32_t trialBoots;  // starts of an image that is not confirmed
  uint32_t starts;      // starts of a confirmed image that have not reached RAN_MS
  uint32_t rolled;      // serial of the image last rolled back
  uint32_t rolling;     // serial of the image whose rollback is in progress
  uint32_t noTarget;    // the other slot did not pass the full check
  uint32_t check;       // FNV-1a of the bytes before it
};

inline uint32_t guardCheck(const GuardRecord &r) {
  const uint8_t *p = reinterpret_cast<const uint8_t *>(&r);
  uint32_t h = 0x811C9DC5;
  for (size_t i = 0; i < offsetof(GuardRecord, check); i++) h = (h ^ p[i]) * 0x01000193;
  return h;
}

inline bool guardValid(const GuardRecord &r) {
  return r.magic == GUARD_MAGIC && r.version == GUARD_VERSION && r.check == guardCheck(r);
}

// The newest intact record into r; -1 and a blank r if neither copy holds one, else the copy it came from.
template <class Flash> int loadGuard(Flash &flash, GuardRecord &r) {
  GuardRecord copy[2];
  int best = -1;
  for (int i = 0; i < 2; i++) {
    if (!flash.read(i ? GUARD_B : GUARD_A, reinterpret_cast<uint8_t *>(&copy[i]), sizeof(GuardRecord))) continue;
    if (guardValid(copy[i]) && (best < 0 || static_cast<int32_t>(copy[i].seq - copy[best].seq) > 0)) best = i;
  }
  if (best < 0) memset(&r, 0, sizeof(r));
  else r = copy[best];
  return best;
}

// Writes r as the newest record unless flash already holds it. False if it does not read back.
template <class Flash> bool storeGuard(Flash &flash, GuardRecord r) {
  GuardRecord now;
  const int copy = loadGuard(flash, now);
  r.magic = GUARD_MAGIC;
  r.version = GUARD_VERSION;
  r.seq = now.seq;
  r.check = guardCheck(r);
  if (copy >= 0 && !memcmp(&r, &now, sizeof(r))) return true;
  r.seq = now.seq + 1;
  r.check = guardCheck(r);
  const uint32_t at = copy == 0 ? GUARD_B : GUARD_A;
  GuardRecord back;
  return flash.erase(at) && flash.write(at, reinterpret_cast<const uint8_t *>(&r), sizeof(r)) &&
         flash.read(at, reinterpret_cast<uint8_t *>(&back), sizeof(back)) && !memcmp(&back, &r, sizeof(r));
}

// What holds for this run.
struct GuardState {
  int running = 0;      // 1 or 2; anything else: nothing is rolled back and nothing installed
  uint32_t serial = 0;  // of the running image
  bool confirmed = false;
  bool target = false;  // the other slot can be rolled back to
  uint32_t rolled = 0;  // serial of the rolled-back image, 0 for none
  bool trial() const { return knownSlot(running) && !confirmed && target && serial != rolled; }
};

enum GuardAction { GUARD_RUN, GUARD_RESTART };

// The crash counter of the boot-state sector is cleared, so that the image rolled back to does not start in safe mode.
template <class Flash> void clearCrashes(Flash &flash) {
  ambz2boot::Record b;
  if (!flash.read(BOOT_STATE, reinterpret_cast<uint8_t *>(&b), sizeof(b)) || !ambz2boot::valid(b) || !b.crashes) return;
  b.crashes = 0;
  ambz2boot::seal(b);
  if (flash.erase(BOOT_STATE)) flash.write(BOOT_STATE, reinterpret_cast<const uint8_t *>(&b), sizeof(b));
}

// Clears the type byte of the running image. True if it now reads as cleared.
template <class Flash> bool invalidate(Flash &flash, int running) {
  const uint32_t at = slotOffset(running) + TYPE_OFFSET;
  alignas(4) uint8_t word[4];  // the flash driver reads from an aligned buffer
  if (!flash.read(at, word, 4)) return false;
  word[0] = 0;
  return flash.write(at, word, 4) && flash.read(at, word, 4) && word[0] == 0;
}

// The start of a run: counts it and rolls back when that is due. GUARD_RESTART after a rollback.
// powerOn: the chip has just got power.
template <class Flash>
GuardAction guardBoot(Flash &flash, const Keys &keys, int running, bool powerOn, GuardState &s) {
  s = GuardState();
  s.running = running;
  uint8_t serial[4];
  if (!knownSlot(running) || !flash.read(slotOffset(running) + SERIAL_OFFSET, serial, 4)) {
    s.running = 0;
    return GUARD_RUN;
  }
  s.serial = le32(serial);
  GuardRecord r;
  loadGuard(flash, r);

  if (r.rolling && r.rolling != s.serial) {  // the other image runs: the rollback took place
    r.rolled = r.rolling;
    r.rolling = 0;
  } else if (r.rolling) {
    uint8_t type[4];
    if (flash.read(slotOffset(running) + TYPE_OFFSET, type, 4) && type[0] == TYPE_FIRMWARE) {
      // The power went before the type byte was cleared.
      if (invalidate(flash, running)) return GUARD_RESTART;
    } else {
      // Cleared, and the boot loader took this image all the same: it is never invalidated or restarted again.
      r.rolled = s.serial;
      r.rolling = 0;
    }
  }

  s.confirmed = s.serial == r.confirmed;
  if (!s.confirmed) {
    if (r.trial != s.serial) {
      r.trial = s.serial;
      r.trialBoots = r.starts = r.noTarget = 0;
    }
    if (r.trialBoots < 0xFF) r.trialBoots++;
  }
  ambz2boot::Record b;
  const bool deliberate = flash.read(BOOT_STATE, reinterpret_cast<uint8_t *>(&b), sizeof(b)) && ambz2boot::valid(b) &&
                          (b.flags & ambz2boot::DELIBERATE);
  if (s.confirmed && deliberate) r.starts = 0;

  s.target = !r.noTarget && slotLooksValid(flash, keys, 3 - running);
  const bool due = s.confirmed ? r.starts >= FAILED_STARTS : r.trialBoots > TRIAL_BOOTS;
  if (due && s.target && s.serial != r.rolled) {
    if (slotPasses(flash, keys, 3 - running)) {
      r.rolling = s.serial;
      r.starts = r.trialBoots = 0;
      // Without the record the next start would not know what happened, so nothing is invalidated then.
      if (storeGuard(flash, r)) {
        clearCrashes(flash);
        if (invalidate(flash, running)) return GUARD_RESTART;
      }
    } else {
      r.noTarget = 1;
      s.target = false;
    }
  }
  if (s.confirmed && !powerOn && r.starts < 0xFF) r.starts++;
  s.rolled = r.rolled;
  storeGuard(flash, r);
  return GUARD_RUN;
}

// The running image has proven itself.
template <class Flash> bool guardConfirm(Flash &flash, GuardState &s) {
  GuardRecord r;
  loadGuard(flash, r);
  r.confirmed = s.serial;
  r.trial = s.serial;
  r.starts = r.trialBoots = 0;
  if (static_cast<int32_t>(s.serial - r.rolled) > 0) r.rolled = 0;  // a newer image replaced the rolled-back one
  if (!storeGuard(flash, r)) return false;
  s.confirmed = true;
  s.rolled = r.rolled;
  return true;
}

// A run of a confirmed image has reached RAN_MS.
template <class Flash> void guardRan(Flash &flash) {
  GuardRecord r;
  loadGuard(flash, r);
  if (!r.starts) return;
  r.starts = 0;
  storeGuard(flash, r);
}

// How long the run has been healthy: normal mode and the station joined with an address; after any loss it counts
// anew. The station needs time to join, so a trial whose healthy stretch began within JOIN_GRACE_MS of the start gets
// that much longer before it restarts: enough for the stretch to reach CONFIRM_MS.
class Health {
 public:
  void update(uint32_t now, bool ok) {
    if (!ok) {
      up_ = false;
      return;
    }
    if (up_) return;
    up_ = true;
    since_ = now;
  }
  // When a trial that is not confirmed restarts itself, in milliseconds since the start.
  uint32_t restartAt() const {
    return up_ && since_ <= JOIN_GRACE_MS ? CONFIRM_MS + JOIN_GRACE_MS : TRIAL_RESTART_MS;
  }
  // True once the run has been healthy for CONFIRM_MS and a request from the network has reached the web server.
  bool due(uint32_t now, bool requestSeen) const { return up_ && requestSeen && now - since_ >= CONFIRM_MS; }
  // Milliseconds until then at the earliest, -1 while the run is not healthy.
  int32_t left(uint32_t now) const {
    if (!up_) return -1;
    return now - since_ >= CONFIRM_MS ? 0 : static_cast<int32_t>(CONFIRM_MS - (now - since_));
  }

 private:
  uint32_t since_ = 0;
  bool up_ = false;
};
}
