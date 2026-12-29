// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// selftest.h - a small UF2 file built in RAM, and the writer run on it against a flash model in RAM. The firmware
// confirms itself only if this passes, so an image whose writer is broken is not kept. The host tests build their
// files with the same builder.
#pragma once
#include <memory>
#include <new>
#include "ota_slot.h"

namespace ambz2ota {
static const uint32_t TEST_IMAGE_SIZE = 0x4200;                       // two parts, the second at 0x4000
static const uint32_t TEST_MARK_OFFSET = 0x4000 + HEADER_SIZE + 0x40;
static const uint32_t TEST_BODY_BLOCKS = (TEST_IMAGE_SIZE - SECTOR) / 256;

// The image: our key, serial, the guard's mark, two hashed parts.
inline void testImage(uint8_t *image, const Keys &keys, uint32_t serial) {
  memset(image, 0xFF, TEST_IMAGE_SIZE);
  memcpy(image + KEY_OFFSET, keys.pub, 32);
  const uint32_t first = 0x200, second = 0x120;
  uint8_t *h = image + HEADER_OFFSET;
  putLe32(h, first);
  putLe32(h + 4, 0x4000 - HEADER_OFFSET);
  h[8] = TYPE_FIRMWARE;
  putLe32(image + SERIAL_OFFSET, serial);
  putLe32(image + 0x4000, second);
  putLe32(image + 0x4004, NO_NEXT);
  image[0x4008] = 0x08;
  for (uint32_t i = 0; i < second; i++) image[0x4000 + HEADER_SIZE + i] = static_cast<uint8_t>(i);
  // Inside a hashed part, as in a built image: the full check of a rollback target looks for it there (slot_image.h).
  static const char MARK[] = MSB_GUARD_MARK "0";
  memcpy(image + TEST_MARK_OFFSET, MARK, sizeof(MARK));  // with its end, as a version has

  Hmac256 mac;
  mac.begin(HASH_KEY);
  mac.add(h, HEADER_SIZE);
  mac.finish(image);  // the signature
  mac.begin(HASH_KEY);
  mac.add(image, HEADER_OFFSET + HEADER_SIZE + first);
  mac.finish(image + HEADER_OFFSET + HEADER_SIZE + first);
  mac.begin(HASH_KEY);
  mac.add(image + 0x4000, HEADER_SIZE + second);
  mac.finish(image + 0x4000 + HEADER_SIZE + second);
}

inline uint32_t testTag(uint8_t *to, uint32_t type, const void *value, uint32_t n) {
  to[0] = static_cast<uint8_t>(n + 4);
  to[1] = static_cast<uint8_t>(type);
  to[2] = static_cast<uint8_t>(type >> 8);
  to[3] = static_cast<uint8_t>(type >> 16);
  memcpy(to + 4, value, n);
  return (n + 4 + 3) & ~3u;
}

// Block seq of the file of image, in the order ltchiptool writes it, with statement behind the tags of block 0.
inline void testBlock(uint8_t *block, const uint8_t *image, const Keys &keys, uint32_t seq,
                      const uint8_t *statement) {
  static const uint8_t PART[] = {0x01, 0x20, 0x12, 'o', 't', 'a', '1', 0, 'o', 't', 'a', '2', 0};
  memset(block, 0, UF2_BLOCK);
  putLe32(block, 0x0A324655);
  putLe32(block + 4, 0x9E5D5157);
  putLe32(block + 508, 0x0AB16F30);
  uint32_t flags = 0x2000, addr = 0, len = 0;
  uint8_t *data = block + 32;
  if (seq == 0) {
    flags |= 0x8001;
    uint32_t at = testTag(data, 0xCA25C8, keys.board, strlen(keys.board));
    at += testTag(data + at, 0x00DE43, keys.firmware, strlen(keys.firmware));
    const uint8_t two = 2;
    at += testTag(data + at, 0x6C8492, &two, 1);
    memcpy(data + at + 4, statement, RELSIG_SIZE);
  } else {
    // The data part (16 blocks of its blank first sector, then the image body), then the header part (16 blocks of
    // the first sector). The first block of each part carries the partition tag.
    const uint32_t dataBlocks = 16 + TEST_BODY_BLOCKS;
    const bool header = seq > dataBlocks;
    const uint32_t n = header ? seq - dataBlocks - 1 : seq - 1;
    addr = n * 256;
    len = 256;
    if (header || addr >= SECTOR) memcpy(data, image + addr, len);
    else memset(data, 0xFF, len);
    if (!n) {
      flags |= 0x8000;
      testTag(data + len, 0xC0EE0C, PART, sizeof(PART));
    }
  }
  putLe32(block + 8, flags);
  putLe32(block + 12, addr);
  putLe32(block + 16, len);
  putLe32(block + 20, seq);
  putLe32(block + 24, 1 + 16 + TEST_BODY_BLOCKS + 16);
  putLe32(block + 28, FAMILY_ID);
}

// The number of blocks of such a file.
inline uint32_t testBlockCount() { return 1 + 16 + TEST_BODY_BLOCKS + 16; }

// A slot in RAM that, like NOR flash, only clears bits on a write.
struct RamSlot {
  static const uint32_t SIZE = 0x5000;
  uint8_t *mem;
  uint32_t base;
  bool in(uint32_t at, uint32_t n) const { return at >= base && at - base <= SIZE && n <= SIZE - (at - base); }
  bool read(uint32_t at, uint8_t *to, uint32_t n) {
    if (!in(at, n)) return false;
    memcpy(to, mem + (at - base), n);
    return true;
  }
  bool erase(uint32_t at) {
    if (!in(at, SECTOR) || at % SECTOR) return false;
    memset(mem + (at - base), 0xFF, SECTOR);
    return true;
  }
  bool write(uint32_t at, const uint8_t *from, uint32_t n) {
    if (!in(at, n)) return false;
    for (uint32_t i = 0; i < n; i++) mem[at - base + i] &= from[i];
    return true;
  }
  void feed() {}
};

// The statement every upload of the test file is checked for: the digest of testImage() with serial 2. Committed
// statements sign it (selftest_sig.h); target 0xF2 is taken by no upload.
inline RelRules testRules() {
  RelRules r;
  r.target = REL_TARGET_SELFTEST;
  return r;
}

// Installs the test file into the model through a writer on Flash, which wraps the model (the tests wrap a faulty
// one), and compares the slot with the image. False also without the memory for it. a and b are the statements
// signed with the release and the backup key: a installs the file, b is verified on its own, and a copy of the file
// with one bit flipped, in the signature or in the image, is refused. So an image whose verifier or keys are broken
// fails this test.
template <class Flash, class Verify, class Wrap>
bool writerSelfTest(const Keys &keys, const uint8_t *a, const uint8_t *b, Wrap wrap) {
  std::unique_ptr<uint8_t[]> mem(new (std::nothrow) uint8_t[RamSlot::SIZE]);
  std::unique_ptr<uint8_t[]> image(new (std::nothrow) uint8_t[TEST_IMAGE_SIZE]);
  std::unique_ptr<uint8_t[]> block(new (std::nothrow) uint8_t[UF2_BLOCK]);
  if (!mem || !image || !block) return false;
  testImage(image.get(), keys, 2);
  uint8_t flipped[RELSIG_SIZE];
  memcpy(flipped, a, RELSIG_SIZE);
  flipped[RELSIG_SIGNED + 40] ^= 1;
  // 0: the file as signed; 1: a bit of the signature flipped; 2: a bit of the image flipped.
  for (int round = 0; round < 3; round++) {
    std::unique_ptr<SlotWriter<Flash, Verify>> writer(new (std::nothrow) SlotWriter<Flash, Verify>());
    if (!writer) return false;
    memset(mem.get(), 0, RamSlot::SIZE);  // nothing erased yet
    RamSlot slot{mem.get(), SLOT2};
    Flash flash = wrap(slot);
    writer->begin(flash, keys, 1, 1, 0, false, testRules());
    bool refused = false;
    for (uint32_t i = 0; i < testBlockCount() && !refused; i++) {
      testBlock(block.get(), image.get(), keys, i, round == 1 ? flipped : a);
      if (round == 2 && i == 40) block[32] ^= 1;
      refused = writer->write(block.get(), UF2_BLOCK) != nullptr;
      flash.feed();
    }
    if (!refused) refused = writer->finish() || writer->sign();
    if (round) {
      if (!refused) return false;
    } else if (refused || memcmp(mem.get(), image.get(), TEST_IMAGE_SIZE)) {
      return false;
    }
  }
  RelStatement first, second;
  return relsigParse(a, first) && relsigParse(b, second) && second.target == first.target &&
         second.length == first.length && !memcmp(first.digest, second.digest, 32) &&
         !Verify::check(a, keys.release) && !Verify::check(b, keys.backup);
}

inline bool writerSelfTest(const Keys &keys, const uint8_t *a, const uint8_t *b) {
  return writerSelfTest<RamSlot, RelVerify>(keys, a, b, [](RamSlot &s) { return s; });
}
}
