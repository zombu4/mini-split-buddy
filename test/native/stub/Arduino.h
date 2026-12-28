// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Arduino.h stub for the host-side tests: only what acaux.cpp, config.cpp and the headers they include use.
#pragma once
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
#define strlen_P strlen
#define strcmp_P strcmp
#define strncpy_P strncpy
#define memcpy_P memcpy
#define snprintf_P snprintf
class String {
 public:
  std::string s;
  String() {}
  String(const char *c) : s(c ? c : "") {}
  String &operator=(const char *c) { s = c ? c : ""; return *this; }
  const char *c_str() const { return s.c_str(); }
};
extern uint32_t fake_ms;
inline uint32_t millis() { return fake_ms; }
inline void yield() {}

// A 1 MB flash chip in RAM, behind the parts of the ESP8266 core EspClass that config.cpp calls. As on NOR flash an
// erase sets a 4 KB sector to 0xFF and a write can only clear bits. The members after mem let a test count the
// operations and make them fail.
struct FlashStub {
  uint8_t mem[0x100000];
  int erases = 0, writes = 0;
  int readFailSector = -1;  // reads of this sector fail
  bool eraseFails = false;  // erase does nothing and reports failure
  bool writeFails = false;  // power lost after the erase: nothing is programmed
  long writeLimit = -1;     // >= 0: only this many bytes are programmed, and the write reports success
  void (*onRead)() = nullptr;  // called for every read, so that a test can look at the state while flash is read
  FlashStub() { memset(mem, 0xFF, sizeof(mem)); }
};
inline FlashStub fakeFlash;

struct EspStub {
  uint32_t getChipId() { return 0x123456; }
  bool flashEraseSector(uint32_t sector) {
    if (fakeFlash.eraseFails || sector >= sizeof(fakeFlash.mem) / 4096) return false;
    memset(fakeFlash.mem + sector * 4096, 0xFF, 4096);
    fakeFlash.erases++;
    return true;
  }
  bool flashWrite(uint32_t address, const uint32_t *data, size_t size) {
    if (fakeFlash.writeFails || address + size > sizeof(fakeFlash.mem)) return false;
    const uint8_t *p = reinterpret_cast<const uint8_t *>(data);
    for (size_t i = 0; i < size; i++)
      if (fakeFlash.writeLimit < 0 || static_cast<long>(i) < fakeFlash.writeLimit) fakeFlash.mem[address + i] &= p[i];
    fakeFlash.writes++;
    return true;
  }
  bool flashRead(uint32_t address, uint32_t *data, size_t size) {
    if (size % 4 || address + size > sizeof(fakeFlash.mem)) return false;
    if (static_cast<int>(address / 4096) == fakeFlash.readFailSector) return false;
    if (fakeFlash.onRead) fakeFlash.onRead();
    memcpy(data, fakeFlash.mem + address, size);
    return true;
  }
};
extern EspStub ESP;
