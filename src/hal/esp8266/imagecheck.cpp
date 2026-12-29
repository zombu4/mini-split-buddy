// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// imagecheck.cpp - see imagecheck.h.
#include "../../imagecheck.h"
#include <eboot_command.h>
#include <flash_hal.h>
#ifdef MSB_ONLINE_UPDATE
#include <memory>
#include <new>
#include "../../release_key.h"
#endif
#ifdef MMU_IRAM_HEAP
#include "tls_budget.h"
#endif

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

#ifdef MSB_ONLINE_UPDATE
// True if a gzip header carries gzip_fw.py's extra field (imagecheck.h): then the file is this project's and is held
// to that form. A gzip file without it is another project's.
static bool projectGzip(const uint8_t *h) {
  return (h[3] & 4) && h[10] == 16 && h[11] == 0 && h[12] == 'M' && (h[13] == 'S' || h[13] == '4');
}

// The fixed bytes of any gzip header (RFC 1952 section 2.3.1): magic, deflate, no reserved flag.
static bool plainGzipOk(const uint8_t *h) { return h[0] == 0x1f && h[1] == 0x8b && h[2] == 8 && !(h[3] & 0xe0); }

static const char *const NOT_GZIP_IMAGE = "this gzip file does not hold an ESP8266 firmware image";

void ImageCheck::begin(bool requireSigned) {
  *this = ImageCheck();
  required_ = requireSigned;
  br_sha256_init(&sha_);
}

// Bytes 16..23 of the file, the length and CRC of the extra field, are left out.
void ImageCheck::hash(const uint8_t *data, size_t len) {
  for (size_t i = 0; i < len;) {
    const uint32_t at = hashed_;
    size_t n = len - i;
    if (at < 16 && n > 16 - at) n = 16 - at;
    if (at >= 16 && at < 24 && n > 24 - at) n = 24 - at;
    if (at < 16 || at >= 24) br_sha256_update(&sha_, data + i, n);
    for (size_t k = n > 4 ? n - 4 : 0; k < n; k++) {
      memmove(isize_, isize_ + 1, 3);
      isize_[3] = data[i + k];
    }
    hashed_ += n;
    i += n;
  }
}

void ImageCheck::hold(const uint8_t *data, size_t len) {
  if (heldLen_ + len <= HELD) {
    memcpy(held_ + heldLen_, data, len);
    heldLen_ += len;
    return;
  }
  size_t over = heldLen_ + len - HELD;  // bytes that are now known to be covered
  const size_t fromHeld = over < heldLen_ ? over : heldLen_;
  hash(held_, fromHeld);
  memmove(held_, held_ + fromHeld, heldLen_ - fromHeld);
  heldLen_ -= fromHeld;
  over -= fromHeld;
  hash(data, over);
  memcpy(held_ + heldLen_, data + over, len - over);
  heldLen_ += len - over;
}

const char *ImageCheck::signedError() const {
  if (heldLen_ != HELD || !relsigParse(held_, statement_)) return "the file carries no release signature";
  if (const char *why = relsigVerifyEither(held_, RELSIG_RELEASE_KEY, RELSIG_BACKUP_KEY)) return why;
  uint8_t digest[32];
  br_sha256_out(&sha_, digest);
  // eboot inflates as many bytes as the last 4 of the file say, so those have to be the ones under the signature.
  if (statement_.length != hashed_ || memcmp(digest, statement_.digest, 32) || memcmp(isize_, held_ + RELSIG_SIZE, 4))
    return "the file does not match its signature";
  return nullptr;
}
#else
void ImageCheck::begin() { *this = ImageCheck(); }
#endif

void ImageCheck::add(const uint8_t *data, size_t len) {
#ifdef MSB_ONLINE_UPDATE
  hold(data, len);
#endif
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
#ifdef MSB_ONLINE_UPDATE
    // Another project's gzip file, with the check off: no CRC of the compressed bytes to hold it to. What it unpacks
    // to is looked at in flash (imageForeignError).
    if (!required_ && !projectGzip(head_)) {
      if (!plainGzipOk(head_)) return NOT_GZIP_IMAGE;
      const uint32_t unpacked = le32(tail_);
      if (unpacked == 0) return "gzip image is empty";
      return unpacked > stagingStart ? "image is too large to unpack below the stored upload" : nullptr;
    }
#endif
    if (!gzHeaderOk(head_)) return NOT_BUILD_GZIP;
    if (pos_ - GZ_HEADER_LEN != le32(head_ + 16)) return "gzip image is incomplete (length does not match)";
    if (crc_ != le32(head_ + 20)) return "gzip image is damaged (CRC does not match)";
    const uint32_t isize = le32(tail_);
    if (isize == 0) return "gzip image is empty";
    // stagingStart is a sector address, so this also holds for the size rounded up to sectors.
    if (isize > stagingStart) return "image is too large to unpack below the stored upload";
#ifdef MSB_ONLINE_UPDATE
    return required_ ? signedError() : nullptr;
#else
    return nullptr;
#endif
  }
#ifdef MSB_ONLINE_UPDATE
  if (required_) return "only a signed .bin.gz of a release is installed";
#endif
  if (first_ != 0xE9) return "not an ESP8266 firmware image (magic byte is not 0xE9)";
#ifdef MSB_ONLINE_UPDATE
  // With the check off, an image without the Arduino core's length field is another project's: there is no CRC to
  // hold it to, and its header and segments are looked at in flash (imageForeignError). Past this line it is only
  // reached by an image whose length field is its length.
  if (!required_ && (pos_ < CRC_FIELDS + 8 || le32(stored_) != pos_)) return nullptr;
#endif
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

const char *imageHeaderError(const uint8_t *data, size_t len, uint32_t chipSize, uint8_t chipMode
#ifdef MSB_ONLINE_UPDATE
                             , bool foreign
#endif
) {
  const bool gz = len >= 2 && data[0] == 0x1f && data[1] == 0x8b;
  const uint8_t *h = data;
#ifdef MSB_ONLINE_UPDATE
  if (gz && foreign && len >= 16 && !projectGzip(data)) return plainGzipOk(data) ? nullptr : NOT_GZIP_IMAGE;
#endif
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

#ifdef MSB_ONLINE_UPDATE
namespace {
// The stored image byte by byte; flash reads take aligned words.
class StoredBytes {
 public:
  StoredBytes(uint32_t start, uint32_t len) : start_(start), len_(len) {}
  void seek(uint32_t at) { at_ = at; }
  uint32_t left() const { return at_ < len_ ? len_ - at_ : 0; }
  uint32_t at() const { return at_; }
  // The next byte, -1 past the end or if flash cannot be read.
  int next() {
    if (at_ >= len_) return -1;
    const uint32_t word = at_ & ~3u;
    if (word != held_) {
      if (!ESP.flashRead(start_ + word, &word_, 4)) return -1;
      held_ = word;
    }
    const uint8_t c = reinterpret_cast<const uint8_t *>(&word_)[at_ & 3];
    at_++;
    return c;
  }
  bool read(uint8_t *out, uint32_t n) {
    while (n--) {
      const int c = next();
      if (c < 0) return false;
      *out++ = static_cast<uint8_t>(c);
    }
    return true;
  }
  void skip(uint32_t n) { at_ += n; }

 private:
  uint32_t start_, len_, at_ = 0, held_ = 0xffffffff, word_ = 0;
};

// Of another project's gzip file: what it unpacks to, kept only as far as a deflate stream can point back.
const uint32_t HISTORY_SECTORS = 9, HISTORY = HISTORY_SECTORS * SECTOR;  // 32 KB and the sector being written
const uint32_t LAYOUT_1M_END = 0x100000;  // below it: the sketch, and the sectors of the 1 MB layout (vault.h)

// The bytes unpacked so far. Without keep() only the first 16, which hold the image header. With it, every byte goes
// into the CRC32 and, 256 at a time, into a ring of free flash, from which the later matches are read back.
class Unpacked {
 public:
  uint8_t head[16];
  uint32_t made = 0, limit = sizeof(head);  // limit: the most there may be

  void keep(uint32_t ring, uint32_t size) {
    ring_ = ring;
    limit = size;
    made = flushed_ = 0;
    crc_ = 0xffffffff;
  }
  // False past the limit, or if the flash cannot be written.
  bool put(uint8_t c) {
    if (made >= limit) return false;
    if (!ring_) {
      head[made++] = c;
      return true;
    }
    // The CRC32 of gzip (RFC 1952 section 8), four bits at a time.
    static const uint32_t CRC[16] = {0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4,
                                     0x4db26158, 0x5005713c, 0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c,
                                     0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c};
    crc_ ^= c;
    crc_ = (crc_ >> 4) ^ CRC[crc_ & 15];
    crc_ = (crc_ >> 4) ^ CRC[crc_ & 15];
    reinterpret_cast<uint8_t *>(piece_)[made - flushed_] = c;
    made++;
    return made - flushed_ < sizeof(piece_) || flush();
  }
  // The byte distance back from the end, -1 if there is none or the flash cannot be read.
  int back(uint32_t distance) {
    if (distance > made || distance > 32768) return -1;
    const uint32_t at = made - distance;
    if (!ring_) return head[at];
    if (at >= flushed_) return reinterpret_cast<const uint8_t *>(piece_)[at - flushed_];
    const uint32_t word = (at % HISTORY) & ~3u;
    if (word != held_) {
      if (!ESP.flashRead(ring_ + word, &word_, 4)) return -1;
      held_ = word;
    }
    return reinterpret_cast<const uint8_t *>(&word_)[at & 3];
  }
  uint32_t crc32() const { return ~crc_; }

 private:
  bool flush() {
    const uint32_t at = flushed_ % HISTORY;
    if (at % SECTOR == 0) {
      yield();
      if (!ESP.flashEraseSector((ring_ + at) / SECTOR)) return false;
    }
    if (!ESP.flashWrite(ring_ + at, piece_, sizeof(piece_))) return false;
    flushed_ += sizeof(piece_);
    held_ = 0xffffffff;
    return true;
  }

  uint32_t ring_ = 0, flushed_ = 0, crc_ = 0, held_ = 0xffffffff, word_ = 0;
  uint32_t piece_[64];
};

// A deflate stream (RFC 1951), read to see which image a gzip file unpacks to and whether all of it is there: eboot
// writes what it unpacks over the running firmware and checks no CRC.
class Inflate {
 public:
  explicit Inflate(StoredBytes &in) : in_(in) {}

  // Unpacks into out from where the stream begins: its first out.limit bytes, or with whole all of it, which then has
  // to end with its last block at exactly out.limit bytes. False if it does not, or is not a deflate stream.
  bool unpack(Unpacked &out, bool whole) {
    bits_ = 0;
    held_ = 0;
    bad_ = false;
    while (whole || out.made < out.limit) {
      const uint32_t last = take(1), type = take(2);
      if (bad_ || type == 3) return false;
      if (type == 0 ? !stored(out, whole)
                    : !(type == 1 ? fixedCodes() : dynamicCodes()) || !block(out, whole))
        return false;
      if (last) break;
      yield();
    }
    return out.made == out.limit;
  }

 private:
  // A canonical Huffman code: how many codes each length has, and the symbols in code order.
  struct Code {
    uint16_t count[16];
    uint16_t symbol[288];
    bool build(const uint8_t *length, int n) {
      uint16_t at[16];
      memset(count, 0, sizeof(count));
      for (int i = 0; i < n; i++) count[length[i]]++;
      int free = 1;
      for (int bits = 1; bits < 16; bits++) {
        free = free * 2 - count[bits];
        if (free < 0) return false;  // more codes than the length has room for
      }
      at[1] = 0;
      for (int bits = 1; bits < 15; bits++) at[bits + 1] = at[bits] + count[bits];
      for (int i = 0; i < n; i++)
        if (length[i]) symbol[at[length[i]]++] = i;
      return true;
    }
  };

  uint32_t take(int n) {
    while (held_ < n) {
      const int c = in_.next();
      if (c < 0) {
        bad_ = true;
        return 0;
      }
      bits_ |= static_cast<uint32_t>(c) << held_;
      held_ += 8;
    }
    const uint32_t value = bits_ & ((1u << n) - 1);
    bits_ >>= n;
    held_ -= n;
    return value;
  }

  int decode(const Code &code) {
    int value = 0, first = 0, index = 0;
    for (int bits = 1; bits < 16; bits++) {
      value |= take(1);
      const int count = code.count[bits];
      if (value - first < count) return code.symbol[index + value - first];
      index += count;
      first = (first + count) << 1;
      value <<= 1;
    }
    return -1;
  }

  bool stored(Unpacked &out, bool whole) {
    bits_ = 0;
    held_ = 0;  // a stored block starts at the next byte
    uint8_t h[4];
    if (!in_.read(h, 4) || (h[0] ^ h[2]) != 0xff || (h[1] ^ h[3]) != 0xff) return false;
    for (uint32_t i = 0, size = h[0] | h[1] << 8; i < size && (whole || out.made < out.limit); i++) {
      const int c = in_.next();
      if (c < 0 || !out.put(c)) return false;
    }
    return true;
  }

  bool fixedCodes() {
    for (int i = 0; i < 288; i++) length_[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
    if (!literal_.build(length_, 288)) return false;
    memset(length_, 5, 30);
    return distance_.build(length_, 30);
  }

  bool dynamicCodes() {
    static const uint8_t ORDER[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    const int literals = take(5) + 257, distances = take(5) + 1, lengths = take(4) + 4;
    memset(length_, 0, 19);
    for (int i = 0; i < lengths; i++) length_[ORDER[i]] = take(3);
    if (bad_ || literals > 286 || distances > 30 || !literal_.build(length_, 19)) return false;
    for (int i = 0; i < literals + distances;) {
      const int symbol = decode(literal_);  // the code of the code lengths
      if (bad_ || symbol < 0) return false;
      if (symbol < 16) {
        length_[i++] = symbol;
        continue;
      }
      if (symbol == 16 && !i) return false;
      const uint8_t value = symbol == 16 ? length_[i - 1] : 0;
      int repeat = symbol == 16 ? 3 + take(2) : symbol == 17 ? 3 + take(3) : 11 + take(7);
      if (bad_ || i + repeat > literals + distances) return false;
      while (repeat--) length_[i++] = value;
    }
    return distance_.build(length_ + literals, distances) && literal_.build(length_, literals);
  }

  // One block of the codes built, up to its end, or without whole to out.limit bytes.
  bool block(Unpacked &out, bool whole) {
    static const uint16_t LENGTH[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                        31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const uint16_t DISTANCE[30] = {1,    2,    3,    4,    5,    7,    9,    13,    17,    25,
                                          33,   49,   65,   97,   129,  193,  257,  385,   513,   769,
                                          1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    while (whole || out.made < out.limit) {
      const int symbol = decode(literal_);
      if (bad_ || symbol < 0 || symbol > 285) return false;
      if (symbol == 256) return true;
      if (symbol < 256) {
        if (!out.put(symbol)) return false;
        continue;
      }
      const int code = symbol - 257;
      uint32_t count = LENGTH[code] + take(code < 8 || code == 28 ? 0 : (code - 4) / 4);
      const int far = decode(distance_);
      if (bad_ || far < 0 || far > 29) return false;
      const uint32_t back = DISTANCE[far] + take(far < 4 ? 0 : (far - 2) / 2);
      if (bad_) return false;
      for (; count && (whole || out.made < out.limit); count--) {
        const int c = out.back(back);
        if (c < 0 || !out.put(c)) return false;
      }
    }
    return true;
  }

  StoredBytes &in_;
  uint32_t bits_ = 0;
  int held_ = 0;
  bool bad_ = false;
  Code literal_, distance_;
  uint8_t length_[320];  // code lengths while a code is built: 286 literal and 30 distance ones at most
};

// The image whose header is at base has all its segments and its checksum byte inside the file; end is then the
// offset behind the checksum byte, which is the last of a 16 byte row.
bool segmentsFit(StoredBytes &in, uint32_t base, uint32_t &end) {
  uint8_t h[8];
  in.seek(base);
  if (!in.read(h, 8) || h[0] != 0xE9 || h[1] < 1 || h[1] > 16) return false;
  uint32_t off = base + 8;
  for (int i = 0; i < h[1]; i++) {
    uint8_t segment[8];  // load address and size
    in.seek(off);
    if (!in.read(segment, 8) || le32(segment + 4) > in.left()) return false;
    off += 8 + le32(segment + 4);
  }
  end = base + ((off - base) | 15) + 1;
  in.seek(0);
  return end <= in.left();
}

static const char *const DAMAGED = "gzip image is damaged (it does not unpack to its CRC32 and length)";

// Everything the walk needs in RAM, on the heap.
struct Walk {
  explicit Walk(StoredBytes &in) : inflate(in) {}
  Inflate inflate;
  Unpacked out;
};
#ifdef MMU_IRAM_HEAP  // the signed 4 MB build, whose memory budget counts this object
static_assert(sizeof(Walk) + 8 <= tlsbudget::IMAGE_WALK, "the gzip walk's object: tls_budget.h");
#endif

// in: the stored file of len bytes at start. The header of what it unpacks to is looked at first, then the whole
// stream against the gzip trailer's CRC32 and length. eboot checks no CRC.
const char *foreignGzipError(StoredBytes &in, uint32_t start, uint32_t len, uint32_t chipSize, uint8_t chipMode) {
  uint8_t h[10];
  in.seek(0);
  if (!in.read(h, 10) || !plainGzipOk(h)) return NOT_GZIP_IMAGE;
  if (projectGzip(h)) return NOT_BUILD_GZIP;  // not reached: the caller tells them apart
  // The optional fields, in the order eboot's uzlib_gzip_parse_header skips them.
  if (h[3] & 4) {
    uint8_t n[2];
    if (!in.read(n, 2)) return NOT_GZIP_IMAGE;
    in.skip(n[0] | n[1] << 8);
  }
  for (uint8_t flag = 8; flag <= 16; flag <<= 1) {  // file name, comment
    if (!(h[3] & flag)) continue;
    int c;
    while ((c = in.next()) > 0) {
    }
    if (c < 0) return NOT_GZIP_IMAGE;
  }
  if (h[3] & 2) in.skip(2);  // header CRC
  const uint32_t deflate = in.at();
  uint8_t trailer[8];  // CRC32 and length of the unpacked bytes
  in.seek(len - 8);
  if (!in.read(trailer, 8)) return NOT_GZIP_IMAGE;
  std::unique_ptr<Walk> walk(new (std::nothrow) Walk(in));
  if (!walk) return "not enough memory to check the file";
  Unpacked &out = walk->out;
  in.seek(deflate);
  if (!walk->inflate.unpack(out, false) || out.head[0] != 0xE9) return NOT_GZIP_IMAGE;
  if (const char *why = imageHeaderError(out.head, sizeof(out.head), chipSize, chipMode)) return why;
  // As for a build's gzip file: eboot cannot patch the flash mode inside it.
  if (out.head[2] != 3 && out.head[2] != chipMode)
    return "gzip image has a flash mode this device may not boot; build with dout";
  // The history goes into free flash just below the stored file, above the running sketch and above the sectors of
  // the 1 MB layout.
  const uint32_t sketch = (ESP.getSketchSize() + SECTOR - 1) & ~(SECTOR - 1);
  const uint32_t floor = sketch > LAYOUT_1M_END ? sketch : LAYOUT_1M_END;
  if (start < floor + HISTORY) return "no room in flash to check the file";
  out.keep(start - HISTORY, le32(trailer + 4));
  in.seek(deflate);
  // The stream has to end where the trailer begins.
  if (!walk->inflate.unpack(out, true) || in.at() != len - 8 || out.crc32() != le32(trailer)) return DAMAGED;
  return nullptr;
}
}  // namespace

const char *imageForeignError(uint32_t start, uint32_t len, uint32_t chipSize, uint8_t chipMode) {
  StoredBytes in(start, len);
  uint8_t h[16];
  if (!in.read(h, sizeof(h))) return "image is cut short";
  if (h[0] == 0x1f && h[1] == 0x8b)
    return projectGzip(h) ? nullptr : foreignGzipError(in, start, len, chipSize, chipMode);
  if (const char *why = imageHeaderError(h, sizeof(h), chipSize, chipMode)) return why;
  // The Arduino core's images carry their length (and a CRC, which finish() holds them to).
  uint8_t stored[4];
  in.seek(CRC_FIELDS);
  if (in.read(stored, 4) && le32(stored) == len) return nullptr;
  static const char *const CUT = "image is cut short (its segments run past the end of the file)";
  uint32_t end = 0, second = 0;
  if (!segmentsFit(in, 0, end)) return CUT;
  // A first image that ends in the first sector is a boot loader: cut before the header and first segment header of
  // what is behind it, the file would replace the start of the running firmware with nothing that starts.
  if (end <= SECTOR && len < SECTOR + 16) return CUT;
  // A boot loader in the first sector with the application behind it (the Arduino core, ESP-IDF style layouts).
  in.seek(SECTOR);
  if (end <= SECTOR && in.left() > 8 && in.next() == 0xE9 && !segmentsFit(in, SECTOR, second)) return CUT;
  return nullptr;
}
#endif

bool imageStagedIsGzip(uint32_t start) {
  uint32_t word = 0;
  return ESP.flashRead(start, &word, 4) && (word & 0xffff) == 0x8b1f;
}

const char *imageCheckStaged(uint32_t start, uint32_t len, int rawModeByte, uint32_t chipSize, uint8_t chipMode
#ifdef MSB_ONLINE_UPDATE
                             , RelStatement *statement, bool requireSigned
#endif
) {
  ImageCheck check;
#ifdef MSB_ONLINE_UPDATE
  check.begin(requireSigned);
#endif
  uint32_t words[64];  // flash reads take aligned words (Esp.cpp flashRead)
  uint8_t *const bytes = reinterpret_cast<uint8_t *>(words);
  for (uint32_t off = 0; off < len; off += sizeof(words)) {
    const uint32_t n = len - off < sizeof(words) ? len - off : sizeof(words);
    if (!ESP.flashRead(start + off, words, (n + 3) & ~3u)) return "stored image cannot be read back";
    if (off == 0) {
      const bool gz = n >= 2 && bytes[0] == 0x1f;
      if (gz) {
#ifdef MSB_ONLINE_UPDATE
        if (const char *why = imageHeaderError(bytes, n, chipSize, chipMode, !requireSigned)) return why;
#else
        if (const char *why = imageHeaderError(bytes, n, chipSize, chipMode)) return why;
#endif
      } else if (rawModeByte >= 0 && n > 2) {
        bytes[2] = static_cast<uint8_t>(rawModeByte);
      }
    }
    check.add(bytes, n);
    if (off % SECTOR == 0) yield();
  }
#ifdef MSB_ONLINE_UPDATE
  const char *why = check.finish(start);
  if (!why && !requireSigned) why = imageForeignError(start, len, chipSize, chipMode);
  if (!why && statement) *statement = check.statement();
  return why;
#else
  return check.finish(start);
#endif
}

const char *imageCheckHeldBack(uint32_t start, uint32_t len, int rawModeByte, uint32_t chipSize, uint8_t chipMode
#ifdef MSB_ONLINE_UPDATE
                               , bool requireSigned
#endif
) {
  eboot_command cmd;
  // Nonzero: no command with a valid magic and CRC (core_esp8266_eboot_command.cpp:35-49).
  const bool have = eboot_command_read(&cmd) == 0;
  eboot_command_clear();
  if (!have) return "no update command to hold back";
#ifdef MSB_ONLINE_UPDATE
  const char *why = imageCheckStaged(start, len, rawModeByte, chipSize, chipMode, nullptr, requireSigned);
#else
  const char *why = imageCheckStaged(start, len, rawModeByte, chipSize, chipMode);
#endif
  if (why) return why;
  eboot_command_write(&cmd);  // the same action and arguments; magic and CRC are set again (:52-62)
  return nullptr;
}
