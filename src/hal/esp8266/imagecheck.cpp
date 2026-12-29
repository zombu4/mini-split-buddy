// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// imagecheck.cpp - see imagecheck.h.
#include "../../imagecheck.h"
#include <eboot_command.h>
#include <flash_hal.h>

static const uint32_t SECTOR = 4096;
static const uint32_t CRC_FIELDS = 0x1010;  // elf2bin.py:34-35: length, then CRC, 4 bytes each

// One byte of the core's crc32() (cores/esp8266/crc32.cpp): polynomial 0x04c11db7, MSB first.
static uint32_t crcByte(uint32_t crc, uint8_t c) {
  crc ^= static_cast<uint32_t>(c) << 24;
  for (int i = 0; i < 8; i++) crc = (crc & 0x80000000u) ? (crc << 1) ^ 0x04c11db7u : crc << 1;
  return crc;
}

static uint32_t le32(const uint8_t *p) {
  return p[0] | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

// The second letter of the gzip extra field's name. "M4" is the file of a 4 MB build: the regular 1 MB firmware
// refuses it, so it cannot be installed over that firmware, which keeps no vault (vault.h).
#if defined(MSB_LAYOUT_4M) || defined(MSB_TRANSITION)
#define IS_LAYOUT_NAME(c) ((c) == 'S' || (c) == '4')
#else
#define IS_LAYOUT_NAME(c) ((c) == 'S')
#endif

// The fixed part of the gzip header gzip_fw.py writes (bytes 4..9, mtime, xfl and os, are not looked at).
static bool gzHeaderOk(const uint8_t *h) {
  return h[0] == 0x1f && h[1] == 0x8b && h[2] == 8 && h[3] == 4 && h[10] == 16 && h[11] == 0 && h[12] == 'M' &&
         IS_LAYOUT_NAME(h[13]) && h[14] == 12 && h[15] == 0;
}

static const char *const NOT_BUILD_GZIP = "not a gzip image written by the build; use firmware.bin.gz of the build";

void ImageCheck::begin() { *this = ImageCheck(); }

void ImageCheck::add(const uint8_t *data, size_t len) {
  for (size_t i = 0; i < len; i++, pos_++) {
    const uint8_t c = data[i];
    if (pos_ == 0) first_ = c;
    if (pos_ == 2) mode_ = c;
    if (pos_ < GZ_HEADER_LEN) head_[pos_] = c;
    memmove(tail_, tail_ + 1, 3);
    tail_[3] = c;
    if (first_ == 0x1f) {
      if (pos_ >= 24) crc_ = crcByte(crc_, c);
    } else {
      // The CRC was computed with the two fields zero (elf2bin.py:178-181).
      const bool field = pos_ >= CRC_FIELDS && pos_ < CRC_FIELDS + 8;
      if (field) stored_[pos_ - CRC_FIELDS] = c;
      crc_ = crcByte(crc_, field ? 0 : c);
    }
  }
}

const char *ImageCheck::finish(uint32_t stagingStart) const {
  if (first_ == 0x1f) {
    if (pos_ < GZ_HEADER_LEN + 8) return "gzip image is cut short";
    if (!gzHeaderOk(head_)) return NOT_BUILD_GZIP;
    if (pos_ - GZ_HEADER_LEN != le32(head_ + 16)) return "gzip image is incomplete (length does not match)";
    if (crc_ != le32(head_ + 20)) return "gzip image is damaged (CRC does not match)";
    const uint32_t isize = le32(tail_);
    if (isize == 0) return "gzip image is empty";
    // stagingStart is a sector address, so this also holds for the size rounded up to sectors.
    if (isize > stagingStart) return "image is too large to unpack below the stored upload";
    return nullptr;
  }
  if (first_ != 0xE9) return "not an ESP8266 firmware image (magic byte is not 0xE9)";
  if (pos_ < CRC_FIELDS + 8) return "image is cut short";
  if (le32(stored_) != pos_) return "image is incomplete (length does not match)";
  if (le32(stored_ + 4) != crc_) return "image is damaged (CRC does not match)";
  return nullptr;
}

// Flash size for the size code in the high nibble of header byte 3, as EspClass::magicFlashChipSize (Esp.cpp); 0 if
// the code is unknown.
static uint32_t sizeOfCode(uint8_t code) {
  switch (code) {
    case 0x0: return 512u * 1024;
    case 0x1: return 256u * 1024;
    case 0x2: return 1024u * 1024;
    case 0x3: return 2048u * 1024;
    case 0x4: return 4096u * 1024;
    case 0x8: return 8192u * 1024;
    case 0x9: return 16384u * 1024;
    default: return 0;
  }
}

const char *imageHeaderError(const uint8_t *data, size_t len, uint32_t chipSize, uint8_t chipMode) {
  const bool gz = len >= 2 && data[0] == 0x1f && data[1] == 0x8b;
  const uint8_t *h = data;
  if (gz) {
    if (len < GZ_HEADER_LEN || !gzHeaderOk(data)) return NOT_BUILD_GZIP;
    h = data + 24;
  }
  // ESP8266 application image header: magic 0xE9, segment count, flash mode, size/frequency byte.
  if (len < 16 || h[0] != 0xE9) return "not an ESP8266 firmware image (magic byte is not 0xE9)";
  if (h[1] < 1 || h[1] > 16) return "not an ESP8266 firmware image (bad segment count)";
  const uint32_t size = sizeOfCode(h[3] >> 4);
  if (!size) return "not an ESP8266 firmware image (bad flash size code)";
  if (size > chipSize) return "image is built for a larger flash chip than this device has";
  if (gz && h[2] != 3 && h[2] != chipMode) return "gzip image has a flash mode this device may not boot; build with dout";
  return nullptr;
}

uint32_t imageStagingStart(uint32_t beginSize) {
  const uint32_t rounded = (beginSize + SECTOR - 1) & ~(SECTOR - 1);
  return FS_PHYS_ADDR > rounded ? FS_PHYS_ADDR - rounded : 0;
}

bool imageStagedIsGzip(uint32_t start) {
  uint32_t word = 0;
  return ESP.flashRead(start, &word, 4) && (word & 0xffff) == 0x8b1f;
}

const char *imageCheckStaged(uint32_t start, uint32_t len, int rawModeByte, uint32_t chipSize, uint8_t chipMode) {
  ImageCheck check;
  uint32_t words[64];  // flash reads take aligned words (Esp.cpp flashRead)
  uint8_t *const bytes = reinterpret_cast<uint8_t *>(words);
  for (uint32_t off = 0; off < len; off += sizeof(words)) {
    const uint32_t n = len - off < sizeof(words) ? len - off : sizeof(words);
    if (!ESP.flashRead(start + off, words, (n + 3) & ~3u)) return "stored image cannot be read back";
    if (off == 0) {
      const bool gz = n >= 2 && bytes[0] == 0x1f;
      if (gz) {
        if (const char *why = imageHeaderError(bytes, n, chipSize, chipMode)) return why;
      } else if (rawModeByte >= 0 && n > 2) {
        bytes[2] = static_cast<uint8_t>(rawModeByte);
      }
    }
    check.add(bytes, n);
    if (off % SECTOR == 0) yield();
  }
  return check.finish(start);
}

const char *imageCheckHeldBack(uint32_t start, uint32_t len, int rawModeByte, uint32_t chipSize, uint8_t chipMode) {
  eboot_command cmd;
  // Nonzero: no command with a valid magic and CRC (core_esp8266_eboot_command.cpp:35-49).
  const bool have = eboot_command_read(&cmd) == 0;
  eboot_command_clear();
  if (!have) return "no update command to hold back";
  if (const char *why = imageCheckStaged(start, len, rawModeByte, chipSize, chipMode)) return why;
  eboot_command_write(&cmd);  // the same action and arguments; magic and CRC are set again (:52-62)
  return nullptr;
}
