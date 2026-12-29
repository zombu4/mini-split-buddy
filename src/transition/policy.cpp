// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// policy.cpp - see policy.h.
#include "policy.h"
#include "../imagecheck.h"

// The high nibble of header byte 3 (cores/esp8266/Esp.cpp magicFlashChipSize).
static const uint8_t CODE_1M = 2, CODE_4M = 4;
// The start of FW_COPYRIGHT (version.h), which every build of this project holds.
static const char NAME[] PROGMEM = "Mini Split Buddy - Copyright";
static const size_t NAME_LEN = sizeof(NAME) - 1;

const char *transitionHeaderRefusal(const uint8_t *data, size_t len, uint32_t chipSize, uint8_t chipMode,
                                    bool vaultVerified) {
  if (const char *why = imageHeaderError(data, len, chipSize, chipMode)) return why;
  const bool gz = data[0] == 0x1f;
  const uint8_t code = (gz ? data[24 + 3] : data[3]) >> 4;
  if (code == CODE_1M) return nullptr;
  if (code != CODE_4M || !gz || data[13] != '4')
    return "only firmware of this project is taken: the 1 MB build, or the .bin.gz file of the 4 MB build";
  if (!vaultVerified) return "the settings vault is not verified, so the flash layout is not changed";
  return nullptr;
}

// True if the len bytes stored at start hold NAME.
static bool named(uint32_t start, uint32_t len) {
  uint32_t words[64];
  const uint8_t *bytes = reinterpret_cast<const uint8_t *>(words);
  size_t matched = 0;  // NAME holds its first letter only once, so no shorter match survives a mismatch
  for (uint32_t off = 0; off < len; off += sizeof(words)) {
    const uint32_t n = len - off < sizeof(words) ? len - off : sizeof(words);
    if (!ESP.flashRead(start + off, words, (n + 3) & ~3u)) return false;
    for (uint32_t i = 0; i < n; i++) {
      if (bytes[i] != pgm_read_byte(NAME + matched)) matched = 0;
      if (bytes[i] == pgm_read_byte(NAME + matched) && ++matched == NAME_LEN) return true;
    }
    yield();
  }
  return false;
}

const char *transitionStagedRefusal(uint32_t start, uint32_t len, uint32_t chipSize, uint8_t chipMode,
                                    bool vaultVerified) {
  uint32_t head[8];
  if (len < sizeof(head) || !ESP.flashRead(start, head, sizeof(head))) return "stored image cannot be read back";
  const uint8_t *h = reinterpret_cast<const uint8_t *>(head);
  if (const char *why = transitionHeaderRefusal(h, sizeof(head), chipSize, chipMode, vaultVerified)) return why;
  if (h[0] != 0x1f && !named(start, len)) return "not a firmware of this project";
  return nullptr;
}
