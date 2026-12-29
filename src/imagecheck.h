// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// imagecheck.h - checks of a firmware image received for an update, before eboot is allowed to install it.
//
// Two kinds of image are taken:
//  - raw firmware.bin: the Arduino core's elf2bin.py stores the image length and a CRC at 0x1010 and 0x1014
//    (tools/elf2bin.py:34-35,174-183).
//  - firmware.bin.gz as written by tools/gzip_fw.py. The gzip trailer's CRC32 is of the decompressed data (RFC 1952
//    section 2.3.1), and inflating on the device needs a 32 KB window (eboot.c:96) on top of the running firmware,
//    so gzip_fw.py adds a CRC of the compressed bytes in a gzip extra field (RFC 1952 section 2.3.1.1), which
//    uzlib skips (tools/sdk/uzlib/src/tinfgzip.c, FEXTRA). Layout, numbers little endian:
//      0  1f 8b 08 04, mtime (4), xfl, os      10-byte gzip header, only FEXTRA set
//      10 XLEN = 16     12 'M' 'S'     14 LEN = 12     ('M' '4' in the file of a 4 MB build)
//      16 length of the deflate stream plus the 8-byte trailer
//      20 CRC of everything from offset 24 to the end
//      24 the first 4 bytes of the raw image (magic, segment count, flash mode, size/frequency)
//      28 deflate stream, then the gzip trailer (CRC32, ISIZE)
// Both CRCs are the one of the core's crc32() (cores/esp8266/crc32.cpp).
//
// With MSB_ONLINE_UPDATE (the signed 4 MB build) the file also has to carry the statement of relsig.h: gzip_fw.py's
// file, then the 116 byte statement, then ISIZE once more, with the length and CRC of the extra field covering both
// (tools/relsign.py, esp_attach). Older firmware takes such a file, and eboot inflates ISIZE bytes. The digest is
// SHA-256 of the file as gzip_fw.py wrote it without bytes 16..23, the length and CRC.
//
// With "Require signed firmware" off (signing.h) that build also takes another project's firmware for this chip: a
// plain gzip file (no extra field of this project) whose first unpacked bytes are an image header for this flash and
// whose deflate stream unpacks to the CRC32 and length of its trailer, and a raw image with such a header and without
// the core's length field, whose segments lie inside the file (imageForeignError).
#pragma once
#include <Arduino.h>
#ifdef MSB_ONLINE_UPDATE
#include "relsig.h"
#endif

static const size_t GZ_HEADER_LEN = 28;  // up to the deflate stream

// Reads an image piece by piece, in order.
class ImageCheck {
 public:
#ifdef MSB_ONLINE_UPDATE
  // requireSigned false ("Require signed firmware" off, signing.h): no statement, and another project's image is not
  // held to the form of this one's; imageForeignError() then looks at the stored image.
  void begin(bool requireSigned = true);
#else
  void begin();
#endif
  void add(const uint8_t *data, size_t len);
  // nullptr if the image that was added is whole, else why it is refused. stagingStart is the flash address the
  // image is stored at: eboot inflates a gzip image from there to address 0 (eboot.c:98-180), so the inflated
  // image has to end at or before it.
  const char *finish(uint32_t stagingStart) const;
  bool gzip() const { return first_ == 0x1f; }
  uint32_t length() const { return pos_; }
  uint8_t modeByte() const { return mode_; }  // byte 2 as added
#ifdef MSB_ONLINE_UPDATE
  // The statement of an image finish() accepted.
  const RelStatement &statement() const { return statement_; }
#endif

 private:
  uint32_t pos_ = 0, crc_ = 0xffffffff;
  uint8_t first_ = 0, mode_ = 0;
  uint8_t head_[GZ_HEADER_LEN] = {0};  // the first bytes (gzip header)
  uint8_t stored_[8] = {0};            // raw image: length and CRC at 0x1010
  uint8_t tail_[4] = {0};              // the last 4 bytes (gzip ISIZE)
#ifdef MSB_ONLINE_UPDATE
  // The statement and the second ISIZE are not part of the digest, so the last bytes added are held back from it.
  static const size_t HELD = RELSIG_SIZE + 4;
  void hash(const uint8_t *data, size_t len);  // the next bytes of the covered part
  void hold(const uint8_t *data, size_t len);
  const char *signedError() const;
  br_sha256_context sha_;
  uint8_t held_[HELD] = {0};
  uint8_t isize_[4] = {0};  // the last 4 bytes of the covered part
  uint32_t heldLen_ = 0, hashed_ = 0;
  mutable RelStatement statement_;
  bool required_ = true;
#endif
};

// Check the start of an upload before anything is written: an ESP8266 image (raw, or gzip by gzip_fw.py) that fits
// the chip. chipSize: real flash size in bytes. chipMode: the flash mode byte the chip runs with now; a gzip image
// cannot be patched to it (Updater.cpp:416-417), so it has to be DOUT (3) or equal. nullptr if accepted.
// foreign ("Require signed firmware" off): a gzip file without this project's extra field passes on its gzip header.
const char *imageHeaderError(const uint8_t *data, size_t len, uint32_t chipSize, uint8_t chipMode
#ifdef MSB_ONLINE_UPDATE
                             , bool foreign = false
#endif
);

#ifdef MSB_ONLINE_UPDATE
// With the check off: why the stored image of len bytes at start cannot be a firmware for this chip, nullptr if it
// can. A plain gzip file has to unpack to an image header that fits the flash and boots in chipMode, and all of it to
// the CRC32 and length of its trailer; the last 32 KB unpacked are kept in 36 KB of free flash just below start,
// which are erased and written for it. A raw image has to have such a header and, without the core's length field, its
// segments inside the file. This project's gzip files pass here: ImageCheck holds them to their form.
const char *imageForeignError(uint32_t start, uint32_t len, uint32_t chipSize, uint8_t chipMode);
#endif

// Where Update.begin(beginSize) stores a sketch: below the filesystem area (Updater.cpp:122-127).
uint32_t imageStagingStart(uint32_t beginSize);

// True if the image stored at start begins with the gzip magic.
bool imageStagedIsGzip(uint32_t start);

#ifdef MSB_ONLINE_UPDATE
struct RelStatement;
#endif
// Read the stored image of len bytes back from flash and check it (ImageCheck, and imageHeaderError for gzip).
// rawModeByte >= 0 replaces byte 2 of a raw image: Updater writes the chip's flash mode there
// (Updater.cpp:414-435), and the CRC is of the byte as built. nullptr if it is whole.
const char *imageCheckStaged(uint32_t start, uint32_t len, int rawModeByte, uint32_t chipSize, uint8_t chipMode
#ifdef MSB_ONLINE_UPDATE
                             , RelStatement *statement = nullptr,  // of a signed image that passes
                             bool requireSigned = true
#endif
);

// imageCheckStaged for an image whose eboot command Update.end() has just written (Updater.cpp:344-350). The command
// is taken out of RTC memory for the time of the read-back and written back only if the image passes, so that a reset
// during the read-back starts the running firmware and installs nothing. eboot_command_read / _clear / _write:
// cores/esp8266/eboot_command.h:28-30. On a refusal no command is left. A reset between Update.end() writing the
// command and this function removing it still installs the image.
const char *imageCheckHeldBack(uint32_t start, uint32_t len, int rawModeByte, uint32_t chipSize, uint8_t chipMode
#ifdef MSB_ONLINE_UPDATE
                               , bool requireSigned = true
#endif
);
