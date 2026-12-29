// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// vault.h - a copy of the settings, and of the SDK's sectors, that survives a change of the flash layout. Only on a
// chip of 4 MB or more. Built into the transition firmware (MSB_TRANSITION, 1 MB layout eagle.flash.1m64.ld) and the
// 4 MB firmware (MSB_LAYOUT_4M, ld/eagle.flash.4m.vault.ld); the regular 1 MB firmware has neither.
// Flash offsets, all above the 1 MB layout and, in the 4 MB layout, above _FS_end (0x3F0000):
//   0x3F0000-0x3F3FFF  kept copy of 0xFC000-0xFFFFF (RF calibration and SDK parameters of the 1 MB layout)
//   0x3F6000, 0x3F7000 two vault slots, written in turn
//   0x3FC000-0x3FFFFF  the same four sectors where the 4 MB layout has them (core_esp8266_phy.cpp:352-356: RF
//                      calibration at chip size - 16 KB; the SDK keeps its parameters in the three sectors after it).
//                      Written by the transition firmware only.
#pragma once
#include "config.h"

enum VaultState : uint8_t {
  VAULT_UNSUPPORTED,  // the chip is smaller than 4 MB, or does not address its upper part
  VAULT_NONE,         // nothing stored yet
  VAULT_OK,           // holds the settings in force (transition: and both radio copies read back as the sources are)
  VAULT_BEHIND,       // holds another record than the one in force
  VAULT_FAILED,       // a flash read, erase or write did not succeed
  VAULT_UNREADABLE,   // damaged, unreadable or written by a newer firmware: left as it is
  VAULT_CHOOSE,       // transition: both layouts hold settings saved since they last agreed; the user chooses
  VAULT_UNCHECKED     // transition in safe mode: holds a record; nothing was checked or copied
};

VaultState vaultState();
const char *vaultStateName();
// The record of the newest intact vault slot; false if there is none.
bool vaultReadRecord(Config &out);

#ifdef MSB_TRANSITION
// Which settings the 4 MB build gets when both layouts hold newer ones (VAULT_CHOOSE).
enum VaultChoice : uint8_t { CHOOSE_NOT, CHOOSE_1M, CHOOSE_4M };
// Brings the radio copies and the vault up to date from the stored settings of the 1 MB layout, which are only read,
// as are the 4 MB layout's copies. out is the settings in force (the 1 MB layout's stored ones, else what the vault
// got); false if there are none, and out is then not to be used. vaultState() is VAULT_OK only if everything was read
// back as it should be. The vault keeps newer settings of the 4 MB build over unchanged ones of the 1 MB layout.
bool vaultRefresh(Config &out, VaultChoice choice = CHOOSE_NOT);
// True after vaultRefresh() if the vault holds other settings than the 1 MB layout: the 4 MB build's.
bool vaultDiffers();
// Safe mode: sets vaultState() from the vault alone, writing nothing.
void vaultInspect();
#endif

#ifdef MSB_LAYOUT_4M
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
#endif
