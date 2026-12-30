// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// umm_heap_select.h stub: the guard of cores/esp8266/umm_malloc/umm_heap_select.h, counted so that a test can see which
// heap was selected.
#pragma once

inline int fakeIramSelected = 0;

struct HeapSelectIram {
  HeapSelectIram() { fakeIramSelected++; }
  ~HeapSelectIram() { fakeIramSelected--; }
};
