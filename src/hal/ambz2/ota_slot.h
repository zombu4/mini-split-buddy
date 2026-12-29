// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ota_slot.h - takes a LibreTiny UF2 file piece by piece and installs its image into the slot that is not running
// (flash access: slot_image.h). The order of writes keeps the slot unbootable until the whole image has been checked:
//   1. the first sector of the slot is erased,
//   2. the image from its second sector on is written as it arrives, each sector erased once before its first write,
//   3. the first sector, held in RAM, is checked together with what flash holds, and written without the signature,
//   4. sign() writes the 32 byte signature (Realtek's own updater writes these bytes last too, ota_8710c.c).
// With the check off, an image without the guard's mark or with a serial number not above the running one's is taken
// too. The boot loader would not choose such an older image, and another firmware brings no way back with it, so
// sign() then clears the type byte of the running image: there is no trial and no rollback for that install.
// Block 0 carries the release statement (../../relsig.h) in the zeros behind its tags' terminator. It is verified, and
// held against the rules of the path the file came by, before anything is erased; its digest is compared in finish()
// against what flash holds. With "Require signed firmware" off (rules.required false) any image of this chip that
// fits the slot is taken: no statement, board tag, firmware tag, serial number or guard mark is asked for; the UF2
// format, the family, the slot bounds, the public key, the type byte and the image's hashes stay. The digest is SHA-256 of (SHA-256 of image bytes 0x0000..0x0FFF followed by SHA-256 of
// the bytes from 0x1000 to the image end), with the header's signature bytes as in the file: the two halves allow a
// check-only run to hash the body as it passes, although the first sector arrives last.
// The UF2 holds the image in two parts for each slot: a data part (its first sector blank), then a header part with
// the first sector. Parts for the serial flasher alone (bootloader, partition table) are left out.
// A check-only run parses and hashes the file and writes nothing.
#pragma once
#include <new>
#include "../../relsig.h"
#include "guard_rules.h"
#include "slot_image.h"

namespace ambz2ota {
static const uint32_t UF2_BLOCK = 512;

// The verifier of the writer; the host tests put broken ones in its place.
struct RelVerify {
  static const char *check(const uint8_t *statement, const uint8_t *key) { return relsigVerify(statement, key); }
};

inline void imageDigest(const uint8_t *first, Sha256 body, uint8_t out[32]) {
  uint8_t halves[64];
  Sha256 sha;
  sha.add(first, SECTOR);
  sha.finish(halves);
  body.finish(halves + 32);
  sha.reset();
  sha.add(halves, sizeof(halves));
  sha.finish(out);
}

template <class Flash, class Verify = RelVerify> class SlotWriter {
 public:
  SlotWriter() = default;
  SlotWriter(const SlotWriter &) = delete;
  ~SlotWriter() { delete[] early_; }

  // running: the slot that runs (1 or 2); the other one is written. running and rolledBack serial numbers bound what
  // is installed, and rules what the release statement has to say; a check-only run has no serial or number rule.
  void begin(Flash &flash, const Keys &keys, int running, uint32_t runningSerial, uint32_t rolledBack,
             bool checkOnly, const RelRules &rules) {
    rules_ = rules;
    if (checkOnly) rules_.running = 0;
    flash_ = &flash;
    keys_ = &keys;
    target_ = knownSlot(running) ? 3 - running : 0;
    base_ = slotOffset(target_);
    runningSerial_ = runningSerial;
    rolledBack_ = rolledBack;
    checkOnly_ = checkOnly;
    if (!target_) fail("the running image slot is not known");
    if (checkOnly && !error_) {
      early_ = new (std::nothrow) uint8_t[EARLY_SIZE];
      if (!early_) fail("not enough memory to check the file");
    }
  }

  // After begin(): also take a file with the test builds' firmware tag.
  void allowTestBuild() { testAllowed_ = true; }

  // nullptr while all is well, else why the file is refused; the refusal stays.
  const char *write(const uint8_t *data, size_t len) {
    while (len && !error_) {
      const size_t n = len < UF2_BLOCK - fill_ ? len : UF2_BLOCK - fill_;
      memcpy(block_ + fill_, data, n);
      fill_ += n;
      data += n;
      len -= n;
      if (fill_ == UF2_BLOCK) {
        take();
        fill_ = 0;
      }
    }
    return error_;
  }

  // The end of the file: checks all of it and, unless this is a check-only run, writes the first sector without the
  // signature.
  const char *finish() {
    if (error_) return error_;
    if (fill_ || !count_ || seq_ != count_ || parts_ != 2 || headerMask_ != 0xFFFF || bodyEnd_ == SECTOR)
      return fail("the file is incomplete");
    if (rules_.required && statement_.length != bodyEnd_) return fail("the file does not match its signature");
    if (header_[TYPE_OFFSET] != TYPE_FIRMWARE) return fail("not a firmware image");
    if (memcmp(header_ + KEY_OFFSET, keys_->pub, 32)) return fail("the image is signed for another device");
    serial_ = le32(header_ + SERIAL_OFFSET);
    if (!checkOnly_ && rules_.required) {
      if (serial_ <= runningSerial_) return fail("the file is older than the running firmware: build it again");
      if (serial_ == rolledBack_) return fail("this file was rolled back: build it again");
    }
    if (const char *why = checkOnly_ ? checkStream() : checkFlash()) return fail(why);
    if (checkOnly_) {
      done_ = true;
      return nullptr;
    }
    uint8_t signature[SIGNATURE_SIZE];
    memcpy(signature, header_, SIGNATURE_SIZE);
    memset(header_, 0xFF, SIGNATURE_SIZE);
    const bool written = flash_->write(base_, header_, SECTOR) && reads(base_, header_, SECTOR);
    memcpy(header_, signature, SIGNATURE_SIZE);
    if (!written) return fail("flash write failed");
    committed_ = true;
    done_ = true;
    return nullptr;
  }

  // Writes the signature of a finished image: from here on the boot loader can take it. Where replacesRunning() holds,
  // the running image is then made invalid. The signature goes first, so that a power cut leaves a slot to start.
  const char *sign() {
    if (error_) return error_;
    if (!committed_) return fail("no checked image to install");
    if (!flash_->write(base_, header_, SIGNATURE_SIZE) || !reads(base_, header_, SIGNATURE_SIZE))
      return fail("flash write failed");
    if (replacesRunning() && !invalidate(*flash_, 3 - target_)) {
      uint8_t type = 0;
      // Still valid: the new image is taken back, so that what was reported is what starts.
      if (flash_->read(slotOffset(3 - target_) + TYPE_OFFSET, &type, 1) && type == TYPE_FIRMWARE) {
        flash_->erase(base_);
        erased_ = committed_ = false;
        return fail("flash write failed");
      }
    }
    signed_ = true;
    return nullptr;
  }

  // Once finish() has succeeded: the image carries the guard's mark, as Mini Split Buddy does.
  bool guarded() const { return guarded_; }
  // Once finish() has succeeded: installing it leaves no way back (only possible with the check off).
  bool replacesRunning() const { return !rules_.required && (!guarded_ || serial_ <= runningSerial_); }
  uint32_t serial() const { return serial_; }

  // Gives up: whatever was written is left without a first sector. An untouched or a signed slot is left alone.
  void abort() {
    if (erased_ && !signed_) {
      flash_->erase(base_);
      erased_ = committed_ = false;
    }
    if (!signed_) fail("the upload was given up");
  }

  const char *error() const { return error_; }
  const RelStatement &statement() const { return statement_; }  // once block 0 has been taken
  bool checkOnly() const { return checkOnly_; }
  bool done() const { return done_ && !error_; }  // finish() succeeded
  bool signedImage() const { return signed_; }
  bool erasedSlot() const { return erased_; }

 private:
  static const uint32_t EARLY_SIZE = 0x4000;  // of a check-only run: the image bytes 0x1000..0x4FFF

  const char *fail(const char *why) {
    if (!error_) error_ = why;
    return error_;
  }

  bool reads(uint32_t at, const uint8_t *want, uint32_t n) {
    uint8_t got[256];
    for (uint32_t done = 0; done < n;) {
      const uint32_t step = n - done < sizeof(got) ? n - done : sizeof(got);
      if (!flash_->read(at + done, got, step) || memcmp(got, want + done, step)) return false;
      done += step;
    }
    flash_->feed();
    return true;
  }

  static bool tagIs(const uint8_t *value, uint32_t n, const char *text) {
    return n == strlen(text) && !memcmp(value, text, n);
  }

  // One 512 byte UF2 block (library-uf2ota, uf2types.h).
  void take() {
    const uint8_t *b = block_;
    if (le32(b) != 0x0A324655 || le32(b + 4) != 0x9E5D5157 || le32(b + 508) != 0x0AB16F30) {
      fail("not a UF2 firmware file");
      return;
    }
    const uint32_t flags = le32(b + 8), addr = le32(b + 12), len = le32(b + 16), seq = le32(b + 20),
                   count = le32(b + 24), family = le32(b + 28);
    if ((flags & 0x1000) || !(flags & 0x2000) || family != FAMILY_ID) {
      fail("the file is for another chip");
      return;
    }
    if (seq != seq_ || (seq && count != count_) || !count || seq >= count) {
      fail("the blocks of the file are out of order");
      return;
    }
    if (len > 476) {
      fail("the file has a damaged block");
      return;
    }
    bool format = false, board = false, firmware = false;
    uint32_t behind = 0;  // the data offset behind the tags' zero terminator, 0: none
    if (flags & 0x8000) {
      uint32_t at = len;
      const uint32_t end = 476 - ((flags & 0x4000) ? 24 : 0);
      while (at + 4 <= end) {
        const uint8_t *tag = b + 32 + at;
        const uint32_t size = tag[0], type = tag[1] | tag[2] << 8 | static_cast<uint32_t>(tag[3]) << 16;
        if (!size || !type) {
          behind = at + 4;
          break;
        }
        if (size < 4 || at + size > end) {
          fail("the file has a damaged block");
          return;
        }
        const uint8_t *value = tag + 4;
        const uint32_t n = size - 4;
        if (type == 0x6C8492) format = true;
        if (type == 0xCA25C8) board = tagIs(value, n, keys_->board);
        if (type == 0x00DE43)
          firmware = tagIs(value, n, keys_->firmware) || (testAllowed_ && tagIs(value, n, keys_->testFirmware));
        if (type == 0xB948DE) {
          fail("the file patches the image for its slot, which this firmware does not do");
          return;
        }
        if (type == 0xC0EE0C && !partInfo(value, n)) return;
        at += (size + 3) & ~3u;
      }
    }
    if (!seq) {
      if (!(flags & 0x8000) || len || !format) fail("not a LibreTiny firmware file");
      else if (!board && rules_.required) fail("the file is for another board");
      else if (!firmware && rules_.required) fail("the file holds another firmware");
      else release(behind, 476 - ((flags & 0x4000) ? 24 : 0));
      count_ = count;
      seq_ = 1;
      return;
    }
    seq_++;
    if (!inTarget_ || !len || (flags & 1)) return;  // another part, or not meant for flash
    data(addr, b + 32, len);
  }

  void release(uint32_t behind, uint32_t end) {
    if (!rules_.required) return;  // no statement is looked at; every check of the image stays
    const uint8_t *raw = block_ + 32 + behind;
    if (!behind || behind + RELSIG_SIZE > end || !relsigParse(raw, statement_)) {
      fail("the file carries no release signature");
      return;
    }
    const char *why = Verify::check(raw, keys_->release);
    if (why) why = Verify::check(raw, keys_->backup);
    if (!why) why = relRefusal(statement_, rules_);
    if (why) fail(why);
  }

  // UF2_TAG_OTA_PART_INFO: three bytes that name, for each way of installing, the partition to write (a number into
  // the list of names that follows; 0: none). An update by the running firmware into image 1 takes the low half of
  // the first byte, into image 2 the high half of the second (uf2ota.c, uf2priv.c).
  bool partInfo(const uint8_t *value, uint32_t n) {
    if (n < 3) {
      fail("the file has a damaged block");
      return false;
    }
    const uint32_t index = target_ == 1 ? value[0] & 0x0F : value[1] >> 4;
    inTarget_ = false;
    if (!index) return true;
    uint32_t at = 3, number = 1;
    while (at < n && number < index) {
      while (at < n && value[at]) at++;
      at++;
      number++;
    }
    const char *want = target_ == 1 ? "ota1" : "ota2";
    if (at + 4 <= n && !memcmp(value + at, want, 4) && (at + 4 == n || !value[at + 4])) {
      inTarget_ = true;
      if (++parts_ > 2) {
        fail("the file holds the image more than twice");
        return false;
      }
    }
    return true;
  }

  void data(uint32_t addr, const uint8_t *bytes, uint32_t len) {
    if (len > 256 || (addr % 256) || (len % 4) || addr >= SLOT_SIZE || addr + len > SLOT_SIZE) {
      fail("the file writes outside the image slot");
      return;
    }
    if (!checkOnly_ && !erased_) {
      if (!flash_->erase(base_)) {
        fail("flash erase failed");
        return;
      }
      erased_ = true;
    }
    if (parts_ == 2) {  // the header part: the first sector, each block once
      if (addr >= SECTOR || len != 256 || (headerMask_ & (1u << (addr / 256)))) {
        fail("the header part of the file is damaged");
        return;
      }
      memcpy(header_ + addr, bytes, len);
      headerMask_ |= 1u << (addr / 256);
      return;
    }
    if (addr < SECTOR) {  // the data part's blank first sector
      for (uint32_t i = 0; i < len; i++)
        if (bytes[i] != 0xFF) {
          fail("the data part of the file is damaged");
          return;
        }
      return;
    }
    if (addr != bodyEnd_) {
      fail("the blocks of the file are out of order");
      return;
    }
    bodyEnd_ = addr + len;
    if (checkOnly_) {
      body_.add(bytes, len);
      stream(addr, bytes, len);
      return;
    }
    memcpy(word_, bytes, len);  // the flash driver reads from an aligned buffer
    if (!(addr % SECTOR) && !flash_->erase(base_ + addr)) {
      fail("flash erase failed");
      return;
    }
    if (!flash_->write(base_ + addr, reinterpret_cast<const uint8_t *>(word_), len)) fail("flash write failed");
  }

  // The check of what flash holds, with the first sector from RAM.
  const char *checkFlash() {
    MarkScan mark;
    auto read = [this](uint32_t at, uint8_t *to, uint32_t n) {
      const uint32_t held = at < SECTOR ? (n < SECTOR - at ? n : SECTOR - at) : 0;
      if (held) memcpy(to, header_ + at, held);
      return held == n || flash_->read(base_ + at + held, to + held, n - held);
    };
    uint8_t chunk[256];
    for (uint32_t at = 0; at < bodyEnd_ && !mark.found();) {
      const uint32_t n = bodyEnd_ - at < sizeof(chunk) ? bodyEnd_ - at : sizeof(chunk);
      if (!read(at, chunk, n)) return "flash read failed";
      mark.add(chunk, n);
      at += n;
      if (!(at % SECTOR)) flash_->feed();
    }
    guarded_ = mark.found();
    if (!guarded_ && rules_.required) return "the image has no boot guard and could not be rolled back";
    Sha256 body;
    for (uint32_t at = SECTOR; at < bodyEnd_;) {
      const uint32_t n = bodyEnd_ - at < sizeof(chunk) ? bodyEnd_ - at : sizeof(chunk);
      if (!read(at, chunk, n)) return "flash read failed";
      body.add(chunk, n);
      at += n;
      if (!(at % SECTOR)) flash_->feed();
    }
    uint8_t digest[32];
    imageDigest(header_, body, digest);
    if (rules_.required && memcmp(digest, statement_.digest, 32)) return "the file does not match its signature";
    return checkImage(read, [this]() { flash_->feed(); }, bodyEnd_);
  }

  // Check-only: the image from its second sector on passes by once. The first part of the image ends after the first
  // sector, which arrives last, so its first 16 KB are held. Every further part starts on a 16 KB boundary with a
  // header of type XIP and is hashed as it passes; finish() then compares where it started with what the first header
  // says.
  void stream(uint32_t addr, const uint8_t *bytes, uint32_t len) {
    mark_.add(bytes, len);
    if (addr < SECTOR + EARLY_SIZE)
      memcpy(early_ + (addr - SECTOR), bytes,
             addr + len <= SECTOR + EARLY_SIZE ? len : SECTOR + EARLY_SIZE - addr);
    if (!inPart_ && !lastSeen_ && len >= 16 &&
        (nextPart_ ? addr == nextPart_ : !(addr % 0x4000) && plausible(addr, bytes))) {
      const uint32_t length = le32(bytes);
      if (!firstPart_) firstPart_ = addr;
      partStart_ = addr;
      partNext_ = le32(bytes + 4);
      partEnd_ = length < SLOT_SIZE ? addr + HEADER_SIZE + length : SLOT_SIZE;
      storedFill_ = 0;
      mac_.begin(HASH_KEY);
      inPart_ = true;
    }
    if (!inPart_) return;
    if (addr < partEnd_) mac_.add(bytes, addr + len <= partEnd_ ? len : partEnd_ - addr);
    for (uint32_t i = 0; i < len && storedFill_ < 32; i++)
      if (addr + i >= partEnd_) stored_[storedFill_++] = bytes[i];
    if (storedFill_ < 32) return;
    uint8_t computed[32];
    mac_.finish(computed);
    if (memcmp(stored_, computed, 32)) partBad_ = true;
    inPart_ = false;
    if (partNext_ == NO_NEXT) lastSeen_ = true;
    else nextPart_ = partStart_ + partNext_;
  }

  static bool plausible(uint32_t addr, const uint8_t *head) {
    const uint32_t length = le32(head), next = le32(head + 4);
    return head[TYPE_OFFSET - HEADER_OFFSET] == 0x08 && length && length < SLOT_SIZE - addr &&
           (next == NO_NEXT || (next && !(next % 0x4000)));
  }

  const char *checkStream() {
    uint8_t digest[32];
    imageDigest(header_, body_, digest);
    if (rules_.required && memcmp(digest, statement_.digest, 32)) return "the file does not match its signature";
    if (!mark_.found()) mark_.add(header_, SECTOR);
    guarded_ = mark_.found();
    if (!guarded_ && rules_.required) return "the image has no boot guard and could not be rolled back";
    const uint32_t have = bodyEnd_ < SECTOR + EARLY_SIZE ? bodyEnd_ : SECTOR + EARLY_SIZE;
    auto read = [this, have](uint32_t at, uint8_t *to, uint32_t n) {
      if (at + n > have) return false;
      for (uint32_t i = 0; i < n; i++) to[i] = at + i < SECTOR ? header_[at + i] : early_[at + i - SECTOR];
      return true;
    };
    const uint32_t next = le32(header_ + HEADER_OFFSET + 4);
    // The first part alone, as if it were the last.
    uint8_t patched[HEADER_SIZE], stored[32], computed[32], chunk[256];
    if (!read(HEADER_OFFSET, patched, HEADER_SIZE) || !read(0, stored, 32)) return "the image is too short";
    Hmac256 mac;
    mac.begin(HASH_KEY);
    mac.add(patched, HEADER_SIZE);
    mac.finish(computed);
    if (memcmp(stored, computed, 32)) return "the header signature does not match";
    const uint32_t length = le32(patched);
    if (length >= have || HEADER_OFFSET + HEADER_SIZE + length + 32 > have)
      return "the first part of the image is too long to be checked without writing it";
    const uint32_t end = HEADER_OFFSET + HEADER_SIZE + length;
    mac.begin(HASH_KEY);
    for (uint32_t at = 0; at < end;) {
      const uint32_t n = end - at < sizeof(chunk) ? end - at : sizeof(chunk);
      read(at, chunk, n);
      mac.add(chunk, n);
      at += n;
    }
    mac.finish(computed);
    read(end, stored, 32);
    if (memcmp(stored, computed, 32)) return "a part of the image does not match its hash";
    if (next == NO_NEXT) return nullptr;
    if (firstPart_ != HEADER_OFFSET + next) return "the parts of the image could not be checked without writing it";
    if (partBad_) return "a part of the image does not match its hash";
    if (!lastSeen_) return "a part of the image ends past its end";
    return nullptr;
  }

  RelRules rules_;
  RelStatement statement_;
  Sha256 body_;  // check-only: the image from its second sector on
  Flash *flash_ = nullptr;
  const Keys *keys_ = nullptr;
  const char *error_ = nullptr;
  int target_ = 0;
  uint32_t base_ = 0, runningSerial_ = 0, rolledBack_ = 0, serial_ = 0;
  uint32_t fill_ = 0, seq_ = 0, count_ = 0, bodyEnd_ = SECTOR, headerMask_ = 0;
  int parts_ = 0;
  bool inTarget_ = false, checkOnly_ = false, erased_ = false, committed_ = false, signed_ = false, done_ = false;
  bool testAllowed_ = false, guarded_ = false;
  alignas(4) uint8_t block_[UF2_BLOCK];
  alignas(4) uint8_t header_[SECTOR];
  uint32_t word_[64];
  // check-only
  uint8_t *early_ = nullptr;
  MarkScan mark_;
  Hmac256 mac_;
  uint8_t stored_[32];
  uint32_t storedFill_ = 0, firstPart_ = 0, nextPart_ = 0, partStart_ = 0, partEnd_ = 0, partNext_ = 0;
  bool inPart_ = false, lastSeen_ = false, partBad_ = false;
};
}
