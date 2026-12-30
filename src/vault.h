// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// vault.h - a copy of the settings that survives a change of the flash layout. Only on a chip of 4 MB or more.
// Flash offsets, all above the 1 MB layout and above _FS_end of ld/eagle.flash.4m.vault.ld (0x3F0000):
//   0x3F0000-0x3F3FFF  not touched: dongles moved from the 1 MB layout hold a copy of its four SDK sectors there
//   0x3F6000, 0x3F7000 two vault slots, written in turn
#pragma once
#include "config.h"

enum VaultState : uint8_t {
  VAULT_UNSUPPORTED,  // the chip is smaller than 4 MB, or does not address its upper part
  VAULT_NONE,         // nothing stored yet
  VAULT_OK,           // holds the settings in force
  VAULT_BEHIND,       // holds another record than the one in force
  VAULT_FAILED,       // a flash read, erase or write did not succeed
  VAULT_UNREADABLE    // damaged, unreadable or written by a newer firmware: left as it is
};

VaultState vaultState();
const char *vaultStateName();
// The record of the newest intact vault slot; false if there is none.
bool vaultReadRecord(Config &out);

// The chip is really 4 MB and the running image's header says so (Esp.cpp:289-307).
bool vaultChipOk();
// The stored settings: of the 4 MB layout's two copies, the 1 MB layout's two and the vault, the one saved last (see
// vault.cpp). Nothing is written. False if there are none. configReadStored() of config.cpp is this.
bool vaultChoose(Config &out);
// True after vaultChoose() found a vault that cannot be read and no other copy of the settings. It stays untouched
// until a factory reset.
bool vaultHeld();
// c has just been saved (reset: by a factory reset; own: by the firmware itself, configSaveOwn()). The vault stays
// marked as holding a factory reset's defaults through saves that are own or change nothing; any other save ends it.
void vaultStored(const Config &c, bool reset, bool own = false);
// Before a firmware upload: brings the vault up to date. False only if there are settings the vault does not hold.
bool vaultBeforeUpdate();
