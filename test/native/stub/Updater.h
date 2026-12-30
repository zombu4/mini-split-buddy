// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Updater.h stub for the host-side tests: the calls of the core's UpdaterClass (cores/esp8266/Updater.cpp) that the
// upload code makes, storing into the flash stub below the filesystem area and writing eboot's command at end().
#pragma once
#include <umm_malloc/umm_heap_select.h>
#include <Arduino.h>
#include <eboot_command.h>
#include <flash_hal.h>

#define U_FLASH 0
#define U_FS 100

class UpdaterClass {
 public:
  bool beganInIram = false;  // the second heap was selected, where Updater takes its buffer from
  bool begin(size_t bytes, int command = U_FLASH) {
    beganInIram = fakeIramSelected > 0;
    const uint32_t rounded = (bytes + 4095) & ~4095u;
    const uint32_t sketch = (ESP.getSketchSize() + 4095) & ~4095u;
    if (running || !bytes || command != U_FLASH || rounded + sketch > FS_PHYS_ADDR) return false;
    start = FS_PHYS_ADDR - rounded;
    size = bytes;
    got = 0;
    running = true;
    return true;
  }
  size_t write(uint8_t *data, size_t n) {
    if (!running || got + n > size) return 0;
    for (uint32_t a = (start + got + 4095) & ~4095u; a < start + got + n; a += 4096) ESP.flashEraseSector(a / 4096);
    ESP.flashWrite(start + got, reinterpret_cast<const uint32_t *>(data), n);
    got += n;
    return n;
  }
  bool end(bool evenIfRemaining = false) {
    if (!running) return false;
    running = false;
    if (got != size && !evenIfRemaining) return false;
    eboot_command cmd{};
    cmd.action = ACTION_COPY_RAW;
    cmd.args[0] = start;
    cmd.args[2] = got;
    eboot_command_write(&cmd);
    return true;
  }
  bool isRunning() { return running; }
  bool isFinished() { return got == size; }
  String getErrorString() { return String("update error"); }
  uint32_t start = 0;
  size_t size = 0, got = 0;
  bool running = false;
};
inline UpdaterClass Update;
