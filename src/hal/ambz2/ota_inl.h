// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// AmebaZ2 side of ../ota.h: no update over the network. A switch of the boot slot cannot be undone by a serial
// flash (design, critique F2), so this build takes updates over the serial port only.
#pragma once

namespace hal::ota {
template <void (*Started)(int), void (*Progress)(unsigned int, unsigned int), void (*Failed)()>
HAL_INLINE void begin(const char *, const char *) {}
HAL_INLINE void handle() {}
}
