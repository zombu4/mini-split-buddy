// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of src/hal/esp8266/imagecheck.cpp: raw and gzip update images, whole, cut short and damaged, the header checks
// and the read-back of a stored image from the flash stub. The images carry no signature, so they are checked with
// "Require signed firmware" off (signed files: test_signed_esp.cpp). The images are written by make_images.py (which
// uses tools/gzip_fw.py): test_imagecheck <raw> <gzip>. Build and run: sh test/native/run.sh
#include "imagecheck.h"
#include <eboot_command.h>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

uint32_t fake_ms = 1000;
EspStub ESP;

static int fails = 0, checks = 0;
static void expect(bool ok, const char *what) { checks++; if (!ok) { fails++; printf("FAIL: %s\n", what); } }

typedef std::vector<uint8_t> Bytes;
static const uint32_t MB = 1024 * 1024;

static Bytes load(const char *path) {
  Bytes b;
  FILE *f = fopen(path, "rb");
  if (!f) { printf("cannot open %s\n", path); exit(1); }
  int c;
  while ((c = fgetc(f)) != EOF) b.push_back(static_cast<uint8_t>(c));
  fclose(f);
  return b;
}

// Added in pieces of the upload buffer's kind, so that fields split across pieces are covered. What passes is then
// looked at in flash, as imageCheckStaged() does with the check off: of a raw image whose length field is not its
// length, only the segments there tell.
static const char *check(const Bytes &b, uint32_t start = 0x80000, size_t piece = 7) {
  ImageCheck c;
  c.begin(false);
  for (size_t i = 0; i < b.size(); i += piece) c.add(b.data() + i, b.size() - i < piece ? b.size() - i : piece);
  if (const char *why = c.finish(start)) return why;
  memcpy(fakeFlash.mem + start, b.data(), b.size());
  return imageForeignError(start, b.size(), 4 * MB, 0);
}

static bool refusedWithCheckOn(const Bytes &b) {
  ImageCheck c;
  c.begin();
  c.add(b.data(), b.size());
  return c.finish(0x80000) != nullptr;
}

static void images(const Bytes &img, uint32_t inflated) {
  expect(!check(img), "whole image accepted");
  expect(!check(img, 0x80000, 2048), "in 2048-byte pieces");
  Bytes b(img.begin(), img.end() - 1);
  expect(check(b) != nullptr, "one byte short refused");
  b = img;
  b.push_back(0);
  expect(check(b) != nullptr, "one byte long refused");
  b.assign(img.begin(), img.begin() + 20);
  expect(check(b) != nullptr, "first bytes only refused");
  const size_t at[] = {40, img.size() / 2, img.size() - 1};
  for (size_t i : at) {
    b = img;
    b[i] ^= 0x10;
    expect(check(b) != nullptr, "a changed bit refused");
  }
  if (img[0] == 0x1f) {
    const uint32_t need = (inflated + 4095) & ~4095u;
    expect(!check(img, need), "inflated image may end where the upload starts");
    expect(check(img, need - 4096) != nullptr, "inflated image that reaches the upload refused");
  }
}

static void headers(const Bytes &raw, const Bytes &gz) {
  expect(!imageHeaderError(raw.data(), raw.size(), MB, 0), "raw accepted");
  expect(!imageHeaderError(gz.data(), gz.size(), MB, 0), "dout gzip accepted on a QIO chip");
  expect(imageHeaderError(raw.data(), 15, MB, 0) != nullptr, "too short");
  expect(imageHeaderError(raw.data(), raw.size(), MB / 2, 0) != nullptr, "raw for a larger chip");
  expect(imageHeaderError(gz.data(), gz.size(), MB / 2, 0) != nullptr, "gzip for a larger chip");
  Bytes b = gz;
  b[26] = 0;  // inner flash mode QIO
  expect(imageHeaderError(b.data(), b.size(), MB, 2) != nullptr, "QIO gzip on a DIO chip refused");
  expect(!imageHeaderError(b.data(), b.size(), MB, 0), "QIO gzip on a QIO chip accepted");
  b = gz;
  b[3] = 8;  // FNAME instead of FEXTRA, as other gzip tools write
  expect(imageHeaderError(b.data(), b.size(), MB, 0) != nullptr, "another tool's gzip refused");
  b = gz;
  b[13] = '4';  // the file of a 4 MB build (tools/gzip_fw.py)
  expect(!imageHeaderError(b.data(), b.size(), 4 * MB, 0), "a file named M4 is taken as one named MS is");
  b = raw;
  b[0] = 0x00;
  expect(imageHeaderError(b.data(), b.size(), MB, 0) != nullptr, "not an image");
  b = raw;
  b[1] = 0;
  expect(imageHeaderError(b.data(), b.size(), MB, 0) != nullptr, "no segments");
}

static void stored(const Bytes &img, uint32_t start) {
  memset(fakeFlash.mem, 0xFF, sizeof(fakeFlash.mem));
  memcpy(fakeFlash.mem + start, img.data(), img.size());
  const uint32_t len = img.size();
  const bool gz = img[0] == 0x1f;
  expect(imageStagedIsGzip(start) == gz, "gzip magic");
  expect(!imageCheckStaged(start, len, gz ? -1 : img[2], MB, 0, nullptr, false), "stored image accepted");
  if (!gz) {
    fakeFlash.mem[start + 2] = 0;  // Updater writes the chip's flash mode here
    expect(!imageCheckStaged(start, len, img[2], MB, 0, nullptr, false), "flash mode byte put back");
    expect(imageCheckStaged(start, len, -1, MB, 0, nullptr, false) != nullptr, "and it is part of the CRC");
  }
  fakeFlash.mem[start + len / 2] ^= 1;
  expect(imageCheckStaged(start, len, gz ? -1 : img[2], MB, 0, nullptr, false) != nullptr, "a flash fault refused");
  fakeFlash.readFailSector = start / 4096;
  expect(imageCheckStaged(start, len, -1, MB, 0, nullptr, false) != nullptr, "read failure refused");
  fakeFlash.readFailSector = -1;
}

// While the stored image is read back there is no eboot command; it returns, unchanged, only if the image passes.
static int readsWithCommand = 0;
static void lookForCommand() {
  eboot_command c;
  if (eboot_command_read(&c) == 0) readsWithCommand++;
}

static void heldBack(const Bytes &img, uint32_t start) {
  memset(fakeFlash.mem, 0xFF, sizeof(fakeFlash.mem));
  memcpy(fakeFlash.mem + start, img.data(), img.size());
  const uint32_t len = img.size();
  const int mode = img[0] == 0x1f ? -1 : img[2];
  eboot_command written{};
  written.action = ACTION_COPY_RAW;
  written.args[0] = start;
  written.args[2] = len;
  eboot_command_write(&written);  // as Update.end() does (Updater.cpp:344-350)
  readsWithCommand = 0;
  fakeFlash.onRead = lookForCommand;
  expect(!imageCheckHeldBack(start, len, mode, MB, 0, false), "held back: good image accepted");
  eboot_command now;
  expect(eboot_command_read(&now) == 0 && now.action == ACTION_COPY_RAW && now.args[0] == start &&
             now.args[1] == 0 && now.args[2] == len, "the command is back");
  expect(readsWithCommand == 0, "no command during the read-back");
  fakeFlash.mem[start + len / 2] ^= 1;
  expect(imageCheckHeldBack(start, len, mode, MB, 0, false) != nullptr, "held back: damaged image refused");
  expect(eboot_command_read(&now) != 0, "and no command is left");
  fakeFlash.mem[start + len / 2] ^= 1;
  expect(imageCheckHeldBack(start, len, mode, MB, 0, false) != nullptr && eboot_command_read(&now) != 0,
         "without a command nothing is installed");
  fakeFlash.onRead = nullptr;
}

int main(int argc, char **argv) {
  if (argc != 3) return 2;
  const Bytes raw = load(argv[1]), gz = load(argv[2]);
  images(raw, raw.size());
  images(gz, raw.size());
  expect(refusedWithCheckOn(raw) && refusedWithCheckOn(gz), "with the check on, neither unsigned image passes");
  headers(raw, gz);
  stored(raw, 0x80000);
  stored(gz, 0x80000);
  heldBack(raw, 0x80000);
  heldBack(gz, 0x80000);
  // FS_start of the stub is 0x40500000: the upload of n bytes is stored below offset 0x300000.
  expect(imageStagingStart(1) == 0x2FF000 && imageStagingStart(4096) == 0x2FF000 && imageStagingStart(4097) == 0x2FE000,
         "staging address as Updater.begin");
  printf("imagecheck: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
