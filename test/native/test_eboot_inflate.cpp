// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Inflates a gzip image the way the ESP8266 bootloader does before it overwrites the running firmware: the gzip branch
// of copy_raw() (bootloaders/eboot/eboot.c of framework-arduinoespressif8266 3.30102.0), with that package's uzlib
// built with its Makefile's flags (run.sh). It is that source compiled for the host, not the xtensa eboot.elf.
// Use: test_eboot_inflate <raw image> <gzip file> [<raw image> <gzip file> ...]
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
extern "C" {
#include "uzlib.h"
}

static const uint32_t SECTOR = 4096;  // FLASH_SECTOR_SIZE
typedef std::vector<uint8_t> Bytes;

static bool load(const char *path, Bytes &out) {
  FILE *f = fopen(path, "rb");
  if (!f) return false;
  for (int c; (c = fgetc(f)) != EOF;) out.push_back(static_cast<uint8_t>(c));
  fclose(f);
  return true;
}

// The staged file as flash holds it: erased bytes behind it.
static const Bytes *staged;
static uint32_t readAt;
static uint8_t readBuf[SECTOR];
static int readFlash(struct uzlib_uncomp *m) {
  for (uint32_t i = 0; i < SECTOR; i++) readBuf[i] = readAt + i < staged->size() ? (*staged)[readAt + i] : 0xFF;
  readAt += SECTOR;
  m->source = readBuf;
  m->source_limit = readBuf + SECTOR;
  return *(m->source++);
}

// nullptr, or why eboot would not write this file's image as raw.
static const char *copy(const Bytes &file, const Bytes &raw) {
  static unsigned char dict[32768];
  const size_t size = file.size();
  if (size < 18 || file[0] != 0x1f || file[1] != 0x8b) return "not a gzip file";
  uint32_t left = 0;
  for (int i = 0; i < 4; i++) left += static_cast<uint32_t>(file[size - 4 + i]) << (8 * i);
  if (left != raw.size()) return "the size the file ends with is not the image's";
  uzlib_init();
  struct uzlib_uncomp m = {};
  m.source = nullptr;
  m.source_limit = nullptr;
  staged = &file;
  readAt = 0;
  m.source_read_cb = readFlash;
  uzlib_uncompress_init(&m, dict, sizeof(dict));
  if (uzlib_gzip_parse_header(&m) != TINF_OK) return "the header is not read (eboot result 5)";
  Bytes written;
  while (left > 0) {
    uint8_t buffer[SECTOR];
    const uint32_t wanted = left > SECTOR ? SECTOR : left;
    m.dest_start = buffer;
    m.dest = buffer;
    m.dest_limit = buffer + wanted;
    const int res = uzlib_uncompress(&m);
    if (res != TINF_DONE && res != TINF_OK) return "the stream is not inflated (eboot result 6)";
    for (uint32_t i = wanted; i < SECTOR; i++) buffer[i] = 0xff;
    written.insert(written.end(), buffer, buffer + SECTOR);
    left -= wanted;
  }
  if (memcmp(written.data(), raw.data(), raw.size())) return "what is written is not the image";
  return nullptr;
}

int main(int argc, char **argv) {
  if (argc < 3 || !(argc & 1)) return 2;
  int fails = 0;
  for (int i = 1; i < argc; i += 2) {
    Bytes raw, file;
    const char *why = !load(argv[i], raw) || !load(argv[i + 1], file) ? "cannot be read" : copy(file, raw);
    printf("eboot inflate, %s: %s\n", argv[i + 1], why ? why : "the image as built");
    if (why) fails++;
  }
  return fails ? 1 : 0;
}
