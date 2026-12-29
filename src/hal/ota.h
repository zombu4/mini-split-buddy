// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ota.h - updates pushed over the network by a developer tool. Uploads through the web page are upload.h.
#pragma once
#include "inline.h"

namespace hal::ota {
// Listens on port 8266, with password unless it is empty. Started is called with the tool's command when an update
// begins, Progress while its bytes arrive, Failed when one did not complete.
template <void (*Started)(int), void (*Progress)(unsigned int, unsigned int), void (*Failed)()>
HAL_INLINE void begin(const char *hostname, const char *password);
HAL_INLINE void handle();  // every loop() pass
}

#include "ota_inl.h"
