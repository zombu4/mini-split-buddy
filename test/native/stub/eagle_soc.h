// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// eagle_soc.h stub for the host-side tests: READ_PERI_REG of the three eFuse words the factory MAC is formed from
// (hal/esp8266/sys_inl.h). The test sets the words.
#pragma once
#include <cstdint>

inline uint32_t fakeEfuse[3] = {0x56000000, 0x00001234, 0x005ccf7f};  // w0, w1, w3
#define READ_PERI_REG(address) fakeEfuse[(address) == 0x3ff00050 ? 0 : (address) == 0x3ff00054 ? 1 : 2]
