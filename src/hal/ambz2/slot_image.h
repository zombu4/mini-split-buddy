// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// slot_image.h - the firmware image of the RTL8720CF as it lies in an image slot, and the check of it. The layout is
// that of ltchiptool (soc/ambz2/util/models/images.py, headers.py):
//   0x000  32 bytes   HMAC-SHA256 over the header at 0x0E0..0x13F ("signature", written last)
//   0x020  32 bytes   public key
//   0x0E0  96 bytes   header of the first sub-image: length (0x0E0), offset of the next sub-image from this header
//                     (0x0E4, 0xFFFFFFFF for the last), image type (0x0E8), serial number (0x0F4)
// Each further sub-image begins with such a header. A sub-image ends in the HMAC-SHA256 over itself; the first one is
// hashed from the start of the slot. The hash key is the board's (boards/_base/realtek-ambz2-image.json, ota1 = ota2).
// The keys are public, so the hashes prove that an image is whole, never who built it.
// Flash is reached through a type with read(offset, buffer, length), erase(offset), write(offset, data, length), all
// with byte offsets into the whole chip and true on success, and feed() for the watchdog.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include "sha256.h"

// The guard's mark in an image, followed by the version: an image without it has no boot guard, could not be rolled
// back and takes no update, so it is not installed.
#define MSB_GUARD_MARK "MSB-AMBZ2-GUARD:"

namespace ambz2ota {
static const uint32_t SLOT1 = 0x010000, SLOT2 = 0x0F0000, SLOT_SIZE = 0x0E0000, SECTOR = 0x1000;
static const uint32_t KEY_OFFSET = 0x20, HEADER_OFFSET = 0xE0, HEADER_SIZE = 0x60, TYPE_OFFSET = 0xE8,
                      SERIAL_OFFSET = 0xF4, SIGNATURE_SIZE = 32, NO_NEXT = 0xFFFFFFFF;
static const uint8_t TYPE_FIRMWARE = 0x02;
static const uint32_t FAMILY_ID = 0xE08F7564;  // RTL8720C in a UF2 file
static const uint8_t HASH_KEY[32] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a,
                                     0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15,
                                     0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x5f};

// What an image has to carry to be taken.
struct Keys {
  uint8_t pub[32];
  const char *board;     // the UF2 board tag
  const char *firmware;  // the UF2 firmware tag (platformio.ini, custom_fw_name)
  const char *testFirmware;  // that of the test builds (env rtl_test_*), taken only when the request asks for one
  const uint8_t *release;  // the two public keys a release statement may be signed with (65 bytes each)
  const uint8_t *backup;
};

// The slot of image 1 or 2; 0 for any other number.
inline uint32_t slotOffset(int slot) { return slot == 1 ? SLOT1 : slot == 2 ? SLOT2 : 0; }
inline bool knownSlot(int slot) { return slot == 1 || slot == 2; }

inline uint32_t le32(const uint8_t *p) {
  return p[0] | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
         static_cast<uint32_t>(p[3]) << 24;
}
inline void putLe32(uint8_t *p, uint32_t v) {
  for (int i = 0; i < 4; i++) p[i] = static_cast<uint8_t>(v >> (8 * i));
}

// Finds MSB_GUARD_MARK followed by a digit in bytes given in order. The mark without a version, as the checking code
// itself holds it, does not count.
class MarkScan {
 public:
  void add(const uint8_t *data, size_t n) {
    static const size_t LEN = sizeof(MSB_GUARD_MARK) - 1;
    const char *mark = MSB_GUARD_MARK;
    for (size_t i = 0; i < n && !found_; i++) {
      const uint8_t c = data[i];
      if (c >= '0' && c <= '9' && seen_ >= LEN) {
        size_t k = 0;
        while (k < LEN && tail_[(seen_ - LEN + k) % LEN] == static_cast<uint8_t>(mark[k])) k++;
        if (k == LEN) found_ = true;
      }
      tail_[seen_ % LEN] = c;
      seen_++;
    }
  }
  bool found() const { return found_; }

 private:
  uint8_t tail_[sizeof(MSB_GUARD_MARK) - 1] = {0};
  uint32_t seen_ = 0;
  bool found_ = false;
};

// Checks the hash of every sub-image of an image of which the first limit bytes exist. read(at, buffer, length) reads
// at an offset into the image. nullptr, or why the image is not whole.
template <class Read, class Feed>
const char *checkImage(Read read, Feed feed, uint32_t limit) {
  uint8_t chunk[256], stored[32], computed[32], head[HEADER_SIZE];
  if (limit < HEADER_OFFSET + HEADER_SIZE) return "the image is too short";
  if (!read(HEADER_OFFSET, head, HEADER_SIZE) || !read(0, stored, 32)) return "flash read failed";
  if (head[TYPE_OFFSET - HEADER_OFFSET] != TYPE_FIRMWARE) return "not a firmware image";
  Hmac256 mac;
  mac.begin(HASH_KEY);
  mac.add(head, HEADER_SIZE);
  mac.finish(computed);
  if (memcmp(stored, computed, 32)) return "the header signature does not match";

  uint32_t start = 0, header = HEADER_OFFSET;
  for (int part = 0; part < 8; part++) {
    if (!read(header, head, HEADER_SIZE)) return "flash read failed";
    const uint32_t length = le32(head), next = le32(head + 4);
    if (length > limit || header + HEADER_SIZE + length + 32 > limit) return "a part of the image ends past its end";
    const uint32_t end = header + HEADER_SIZE + length;
    mac.begin(HASH_KEY);
    for (uint32_t at = start; at < end;) {
      const uint32_t n = end - at < sizeof(chunk) ? end - at : sizeof(chunk);
      if (!read(at, chunk, n)) return "flash read failed";
      mac.add(chunk, n);
      at += n;
      if (!(at % SECTOR)) feed();
    }
    mac.finish(computed);
    if (!read(end, stored, 32)) return "flash read failed";
    if (memcmp(stored, computed, 32)) return "a part of the image does not match its hash";
    if (next == NO_NEXT) return nullptr;
    if (next > limit || header + next < end + 32 || header + next + HEADER_SIZE > limit)
      return "the parts of the image are not in order";
    header += next;
    start = header;
  }
  return "too many parts in the image";
}

// True if the slot has our public key, the firmware type and a header its signature covers: what makes it a rollback
// target at all. A slot whose writing broke off before the signature, or whose type byte was cleared, is none.
template <class Flash> bool slotLooksValid(Flash &flash, const Keys &keys, int slot) {
  if (!knownSlot(slot)) return false;
  const uint32_t base = slotOffset(slot);
  uint8_t pub[32], stored[32], computed[32], head[HEADER_SIZE];
  if (!flash.read(base, stored, 32) || !flash.read(base + KEY_OFFSET, pub, 32) ||
      !flash.read(base + HEADER_OFFSET, head, HEADER_SIZE))
    return false;
  if (memcmp(pub, keys.pub, 32) || head[TYPE_OFFSET - HEADER_OFFSET] != TYPE_FIRMWARE) return false;
  Hmac256 mac;
  mac.begin(HASH_KEY);
  mac.add(head, HEADER_SIZE);
  mac.finish(computed);
  return !memcmp(stored, computed, 32);
}

// The full check of an installed image: what a rollback asks of its target. It has to carry the guard's mark too: an
// image without the guard could never be updated after the rollback.
template <class Flash> bool slotPasses(Flash &flash, const Keys &keys, int slot) {
  if (!slotLooksValid(flash, keys, slot)) return false;
  const uint32_t base = slotOffset(slot);
  MarkScan mark;  // sees each part in the order it is hashed
  const char *why = checkImage(
      [&](uint32_t at, uint8_t *to, uint32_t n) {
        if (!flash.read(base + at, to, n)) return false;
        mark.add(to, n);
        return true;
      },
      [&]() { flash.feed(); }, SLOT_SIZE);
  return !why && mark.found();
}
}
