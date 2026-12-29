// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// policy.h - which firmware files the transition firmware installs.
//  - an image of the 1 MB layout that is this project's (the regular firmware, or this one): always. It is the way
//    back, and it does not move the settings.
//  - the gzip file of a 4 MB build: only while the vault is verified.
//  - everything else: never.
#pragma once
#include <Arduino.h>

// For the start of an upload, before anything is written: imageHeaderError() and the rules above. A raw 1 MB image
// passes here and is looked at again when it is stored.
const char *transitionHeaderRefusal(const uint8_t *data, size_t len, uint32_t chipSize, uint8_t chipMode,
                                    bool vaultVerified);
// For the stored image of len bytes at flash address start, raw or gzip: the same rules, and a raw image has to carry
// this project's copyright line, which a compressed one shows by its gzip header.
const char *transitionStagedRefusal(uint32_t start, uint32_t len, uint32_t chipSize, uint8_t chipMode,
                                    bool vaultVerified);
