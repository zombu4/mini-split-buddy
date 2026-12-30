// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ESP8266 side of ../verify.h. The verification needs about 4.4 KB of stack (the frames of the build's disassembly) and
// loop() has 4 KB, so it runs on the 6200 byte second stack of the core's BearSSL (StackThunk.h), which verify.cpp
// switches to.
#pragma once
#include <Arduino.h>
#include <StackThunk.h>

extern "C" int thunk_msbVerifyRaw(const uint8_t *key, const uint8_t *hash, const uint8_t *sig);

namespace hal::verify {
HAL_INLINE int ecdsaP256(const uint8_t *key, const uint8_t *hash, const uint8_t *sig) {
  // stack_thunk_add_ref() aborts when its malloc fails (StackThunk.cpp), so the block is looked for first.
  if (!stack_thunk_get_refcnt() && ESP.getMaxFreeBlockSize() < 6200 + 64) return -1;
  stack_thunk_add_ref();
  const int ok = thunk_msbVerifyRaw(key, hash, sig);
  stack_thunk_del_ref();
  return ok;
}
}
