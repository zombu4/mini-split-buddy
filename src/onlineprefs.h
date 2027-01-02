// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// onlineprefs.h - the switches of the signed builds: "check once a day" and "Offer pre-releases" of the online update,
// and "Require signed firmware" with the pending request to switch it off (signing.h). They are not in Config
// (config.h), whose version every build shares, but in a record of their own in one sector (hal::store PREFS_OFFSET):
// "MSBO", a version, flags, two zero bytes, the time of a request and a CRC32. A missing, damaged or unknown record
// means the first two off and signed firmware required. It is written only when something changes and erased by a
// factory reset.
#pragma once
#include <cstdint>

struct OnlinePrefs {
  bool daily = false;     // check once a day
  bool offerPre = false;  // offer pre-releases too
  bool unsignedAllowed = false;  // "Require signed firmware" has been switched off
  bool offPending = false;       // switching it off waits for a power cycle
  uint32_t offRequestedAt = 0;   // time of day of that request, 0 if the clock was not set
};

OnlinePrefs onlinePrefsLoad();
// False if flash writes are held (an update is running) or the write failed.
bool onlinePrefsSave(const OnlinePrefs &p);
bool onlinePrefsErase();  // the factory reset: false if the sector may still hold a record

// Two bits of the same record that belong to the cloud link (cloudprefs.h). on (bit 16): the link is switched on.
// belongs (bit 32): the stored cloud record belongs to these settings. Older firmware drops both when it saves a
// switch or resets the settings. onlinePrefsSave() keeps them.
// False if the sector could not be read; with no record, or a damaged one, both are false.
bool cloudBitsGet(bool &on, bool &belongs);
bool cloudBitsSet(bool on, bool belongs);  // false if flash writes are held or the write failed
