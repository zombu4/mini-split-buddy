// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// version.h - the copyright and library notice strings that are compiled into the firmware. The version number
// (FW_VERSION) comes from platformio.ini, the build id (BUILD_ID) from tools/build_id.py.
#pragma once

// Shown by GET /api/v1/info and on the update page, so the linker keeps it in the image.
#define FW_COPYRIGHT                                                        \
  "Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. " \
  "Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE)."

#include "hal/notice.h"  // FW_LIBRARY_NOTICE
