// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// online_sizes.h - the sizes of the two buffers an online job holds. online.cpp allocates by them and the memory budget
// (hal/esp8266/tls_budget.h, tools/heap_budget.py) counts them.
#pragma once
#include <cstdint>

namespace tlsbudget {
const uint32_t HEADER_LINE_MAX = 2048;  // a longer header line is skipped, a longer Location is an error
const uint32_t LINE_EXTRA = 2;          // the carriage return and the terminating zero
const uint32_t LINE_BYTES = HEADER_LINE_MAX + LINE_EXTRA;  // of the buffer a header line is read into
const uint32_t PIECE = 2048;            // of one Range request: records of the asset server stay below 1.4 KB
}
