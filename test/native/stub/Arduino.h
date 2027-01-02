// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Arduino.h stub for the host-side tests: only what acaux.cpp, config.cpp and the headers they include use.
#pragma once
#include <user_interface.h>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#define F(x) (x)
#define PROGMEM
// The core's flash string calls (pgmspace.h). On the host there is one address space, so they are the plain ones.
typedef const char *PGM_P;
#define PSTR(x) (x)
#define FPSTR(x) (x)
#define pgm_read_byte(p) (*reinterpret_cast<const uint8_t *>(p))
#define pgm_read_word(p) (*reinterpret_cast<const uint16_t *>(p))
#define pgm_read_dword(p) (*reinterpret_cast<const uint32_t *>(p))
#define strlen_P strlen
#define strcpy_P strcpy
#define strcmp_P strcmp
#define strncmp_P strncmp
#define strncpy_P strncpy
#define memcpy_P memcpy
#define snprintf_P snprintf
class String {
 public:
  std::string s;
  String() {}
  String(const char *c) : s(c ? c : "") {}
  // What stateJson() (src/web.cpp) uses besides.
  explicit String(int v) : s(std::to_string(v)) {}
  explicit String(unsigned v) : s(std::to_string(v)) {}
  explicit String(long v) : s(std::to_string(v)) {}
  explicit String(unsigned long v) : s(std::to_string(v)) {}
  String(float v, int decimals) {
    char b[48];
    snprintf(b, sizeof(b), "%.*f", decimals, static_cast<double>(v));
    s = b;
  }
  // What mqttLoop() and onMessage() (src/mqtt.cpp) use besides.
  String(unsigned v, unsigned char base) {
    char b[36];
    snprintf(b, sizeof(b), base == 16 ? "%x" : "%u", v);
    s = b;
  }
  String substring(size_t from) const { return String(s.substr(from).c_str()); }
  void replace(char from, char to) {
    for (char &c : s)
      if (c == from) c = to;
  }
  String &operator+=(const char *c) { s += c; return *this; }
  String &operator+=(char c) { s += c; return *this; }
  String &operator+=(const String &o) { s += o.s; return *this; }
  String operator+(const char *c) const { String r = *this; r.s += c; return r; }
  String operator+(const String &o) const { String r = *this; r.s += o.s; return r; }
  bool operator!=(const String &o) const { return s != o.s; }
  // What the event stream writer (src/apiv1.cpp) uses besides.
  bool startsWith(const String &o) const { return s.compare(0, o.s.size(), o.s) == 0; }
  bool endsWith(const String &o) const { return s.size() >= o.s.size() && s.compare(s.size() - o.s.size(), o.s.size(), o.s) == 0; }
  bool concat(const char *c) { s += c; return true; }
  void reserve(size_t n) { s.reserve(n); }
  String &operator=(const char *c) { s = c ? c : ""; return *this; }
  const char *c_str() const { return s.c_str(); }
  // What the handlers of src/web.cpp and src/apiv1.cpp use besides.
  int indexOf(const String &o) const { const size_t at = s.find(o.s); return at == std::string::npos ? -1 : static_cast<int>(at); }
  // What parseCommandField() (src/web.cpp) uses besides.
  size_t length() const { return s.size(); }
  char operator[](size_t i) const { return s[i]; }
  bool operator==(const char *c) const { return s == c; }
  void trim() {
    const size_t a = s.find_first_not_of(" \t\r\n\f\v");
    s = a == std::string::npos ? std::string() : s.substr(a, s.find_last_not_of(" \t\r\n\f\v") - a + 1);
  }
  void toLowerCase() {
    for (char &ch : s)
      if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
  }
};
inline String operator+(const char *a, const String &b) { return String((std::string(a) + b.s).c_str()); }
extern uint32_t fake_ms;
inline uint32_t millis() { return fake_ms; }
// What a test can see of yield(): sector erases since the last one, the most there were, and whether one came while
// the ROM's chip size was raised.
struct FakeYields {
  int since = 0, most = 0;
  bool wide = false;
};
inline FakeYields fakeYields;
inline void yield();
void delay(uint32_t ms);  // defined by the test, or by the web server stub

// The ROM's flash chip descriptor (tools/sdk/include/spi_flash.h:49): accesses end at chip_size.
#ifndef FAKE_FLASH_SIZE
#define FAKE_FLASH_SIZE 0x400000
#endif
struct FakeRomChip {
  uint32_t chip_size = FAKE_FLASH_SIZE;
};
inline FakeRomChip fakeRomChip;
inline FakeRomChip *const flashchip = &fakeRomChip;

// A 4 MB flash chip in RAM (FAKE_FLASH_SIZE), behind the parts of the ESP8266 core EspClass that config.cpp calls. As on NOR flash an
// erase sets a 4 KB sector to 0xFF and a write can only clear bits. The members after mem let a test count the
// operations and make them fail.
struct FlashStub {
  uint8_t mem[FAKE_FLASH_SIZE];
  uint32_t realSize = FAKE_FLASH_SIZE;    // what the chip's ID reports
  uint32_t headerSize = FAKE_FLASH_SIZE;  // what the running image's header says
  uint32_t physical = FAKE_FLASH_SIZE;    // smaller: addresses wrap, as on a chip that reports a false size
  uint32_t sketchSize = 0x80000;
  long opsLeft = -1;  // >= 0: power is lost during this many-th erase or write from now on, which is left half done
  bool touched[FAKE_FLASH_SIZE / 4096] = {};  // sectors an erase or write reached
  int erases = 0, writes = 0;
  int readFailSector = -1;  // reads of this sector fail
  int eraseFailSector = -1;  // erases of this sector fail
  bool eraseFailOnce = false;  // only the next one of them
  bool eraseFails = false;  // erase does nothing and reports failure
  bool writeFails = false;  // power lost after the erase: nothing is programmed
  long writeLimit = -1;     // >= 0: only this many bytes are programmed, and the write reports success
  long cutEraseByte = -1;   // >= 0: an erase that is cut raises bit 1 of this byte of the sector and nothing else
  void (*onRead)() = nullptr;  // called for every read, so that a test can look at the state while flash is read
  FlashStub() { memset(mem, 0xFF, sizeof(mem)); }
};
inline FlashStub fakeFlash;

// Counts down to the power cut: 0 = no power, 1 = this operation is cut off half way, 2 = it completes.
inline int fakePower() {
  if (fakeFlash.opsLeft < 0) return 2;
  if (fakeFlash.opsLeft == 0) return 0;
  return --fakeFlash.opsLeft == 0 ? 1 : 2;
}

struct EspStub {
  uint32_t getChipId() { return 0x123456; }
  uint32_t freeNow = 4294967295u;  // the free heap, for the tests of memory gates
  uint32_t getFreeHeap() { return freeNow; }
  uint32_t maxBlock = 4294967295u;  // the largest free block, for the test of the second stack
  uint32_t getMaxFreeBlockSize() { return maxBlock; }
  uint8_t getCpuFreqMHz() { return 160; }
  uint32_t getFlashChipRealSize() { return fakeFlash.realSize; }
  uint32_t getFlashChipSize() { return fakeFlash.headerSize; }
  uint32_t getSketchSize() { return fakeFlash.sketchSize; }
  uint32_t nextRandom = 0x1234567, randomStep = 0;  // a test that needs different numbers sets a step
  uint32_t random() {
    const uint32_t r = nextRandom;
    nextRandom += randomStep;
    return r;
  }
  // As Esp.cpp:623-634: from the sketch, rounded to sectors, to the filesystem area (FS_start of flash_hal.h).
  uint32_t getFreeSketchSpace() { return 0x300000 - ((fakeFlash.sketchSize + 4095) & ~4095u); }
  uint8_t getFlashChipMode() { return 2; }
  rst_info resetInfo = {REASON_DEFAULT_RST};
  rst_info *getResetInfoPtr() { return &resetInfo; }
  void restart() {}
  bool flashEraseSector(uint32_t sector) {
    if (fakeFlash.eraseFails || sector >= flashchip->chip_size / 4096) return false;
    if (static_cast<int>(sector) == fakeFlash.eraseFailSector) {
      if (fakeFlash.eraseFailOnce) fakeFlash.eraseFailSector = -1;
      return false;
    }
    if (++fakeYields.since > fakeYields.most) fakeYields.most = fakeYields.since;
    const int power = fakePower();
    if (!power) return false;
    sector %= fakeFlash.physical / 4096;
    fakeFlash.touched[sector] = true;
    if (power == 1 && fakeFlash.cutEraseByte >= 0)
      fakeFlash.mem[sector * 4096 + fakeFlash.cutEraseByte] |= 2;
    else
      memset(fakeFlash.mem + sector * 4096, 0xFF, power == 1 ? 2048 : 4096);
    fakeFlash.erases++;
    return power == 2;
  }
  bool flashWrite(uint32_t address, const uint32_t *data, size_t size) {
    if (fakeFlash.writeFails || address + size > flashchip->chip_size) return false;
    const int power = fakePower();
    if (!power) return false;
    if (power == 1) size /= 2;
    address %= fakeFlash.physical;
    for (size_t at = address / 4096; size && at <= (address + size - 1) / 4096; at++) fakeFlash.touched[at] = true;
    const uint8_t *p = reinterpret_cast<const uint8_t *>(data);
    for (size_t i = 0; i < size; i++)
      if (fakeFlash.writeLimit < 0 || static_cast<long>(i) < fakeFlash.writeLimit) fakeFlash.mem[address + i] &= p[i];
    fakeFlash.writes++;
    return power == 2;
  }
  bool flashRead(uint32_t address, uint32_t *data, size_t size) {
    if (size % 4 || address + size > flashchip->chip_size) return false;
    address %= fakeFlash.physical;
    if (static_cast<int>(address / 4096) == fakeFlash.readFailSector) return false;
    if (fakeFlash.onRead) fakeFlash.onRead();
    memcpy(data, fakeFlash.mem + address, size);
    return true;
  }
};
extern EspStub ESP;

inline void yield() {
  fakeYields.since = 0;
  if (flashchip->chip_size != fakeFlash.headerSize) fakeYields.wide = true;
}
