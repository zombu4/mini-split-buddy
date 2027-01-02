// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// cloud_public.h - the public cloud server of the build: its name, its two ports and its two P-256 public keys (the one
// in use and the spare), all in flash. CLOUD_PUBLIC_NAME, CLOUD_PUBLIC_BROKER_PORT, CLOUD_PUBLIC_ENROL_PORT,
// CLOUD_PUBLIC_KEY[91] and CLOUD_PUBLIC_SPARE[91]. src/cloud_server.h is written by tools/set_cloud_server.py;
// without it only test builds compile (tools/cloud_server_guard.py). With -DMSB_TEST_KEYS the test values stand in.
#pragma once
#include <cstdint>
#ifdef MSB_TEST_KEYS
#include "../test/native/test_keys/test_cloud_server.h"
#else
#include "cloud_server.h"
#endif
