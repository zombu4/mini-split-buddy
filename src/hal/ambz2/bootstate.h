// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// bootstate.h - what this platform keeps over a restart, in one flash sector of its own (store_inl.h, BOOT_OFFSET):
// the crash counter and forced safe mode of safemode.h and the two self clean records of retain.h. The rules are here,
// free of hardware calls, so that the host tests run them; safemode.cpp reads and writes the sector.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include "../../cleansched.h"
#include "../../safemode.h"

namespace ambz2boot {
static const uint32_t MAGIC = 0x5AFE0DE2;
static const uint32_t DELIBERATE = 1;  // the firmware is about to restart the chip itself
static const uint32_t FORCE_SAFE = 2;  // enter safe mode on the next boot

struct Record {
  uint32_t magic;
  uint32_t crashes;
  uint32_t flags;
  CleanRecord clean;
  CleanRun run;
  uint32_t check;  // FNV-1a of the bytes before it
};
static_assert(sizeof(Record) % 4 == 0 && offsetof(Record, check) == sizeof(Record) - 4, "Record layout");

inline uint32_t checkOf(const Record &r) {
  const uint8_t *p = reinterpret_cast<const uint8_t *>(&r);
  uint32_t h = 0x811C9DC5;
  for (size_t i = 0; i < offsetof(Record, check); i++) h = (h ^ p[i]) * 0x01000193;
  return h;
}

inline bool valid(const Record &r) { return r.magic == MAGIC && r.check == checkOf(r); }

inline void seal(Record &r) {
  r.magic = MAGIC;
  r.check = checkOf(r);
}

// The start of a run. r holds the sector as read; powerOn says that the chip has just got power, any other reset
// counts as a crash unless the firmware announced it. write is set if the sector has to be written.
inline BootMode onBoot(Record &r, bool powerOn, bool &write) {
  const Record before = r;
  const bool known = valid(r);
  if (!known) memset(&r, 0, sizeof(r));
  const bool deliberate = (r.flags & DELIBERATE) != 0;
  bool forced = (r.flags & FORCE_SAFE) != 0;
  if (powerOn) {
    r.crashes = 0;
    forced = false;
    memset(&r.clean, 0, sizeof(r.clean));
    memset(&r.run, 0, sizeof(r.run));
  } else if (!deliberate && r.crashes < 0xFF) {
    r.crashes++;
  }
  r.flags = 0;
  // A sector with nothing valid in it needs no write while there is nothing to remember.
  if (!known && r.crashes == 0) {
    write = false;
  } else {
    seal(r);
    write = memcmp(&before, &r, sizeof(r)) != 0;
  }
  if (r.crashes >= 6) return BOOT_SAFE_DEFAULTS;
  if (r.crashes >= 3 || forced) return BOOT_SAFE;
  return BOOT_NORMAL;
}

Record &record();            // the record of this run, in RAM (safemode.cpp)
void save();                 // writes it to its sector if it differs from what is there
void restartDeliberately();  // marks the restart as the firmware's own and restarts the chip
}
