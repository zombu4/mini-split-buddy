// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// stack_hold.h - takes the core's BearSSL second stack at boot, while the main heap is still in one piece, and holds it
// for the whole run, so that no update has to find a 6 KB block later. The per-job and per-check references of tls.cpp
// and verify_inl.h nest on top of this one.
#pragma once
#include <Arduino.h>
#include <StackThunk.h>
#include "tls_budget.h"

namespace tlsbudget {
// True if the stack is now held by this call. Without a block for it (stack_thunk_add_ref() would abort) nothing is
// taken: every job and every signature check then takes the stack for itself, after its own look at the heap.
inline bool holdStackAtBoot() {
  if (stack_thunk_get_refcnt() || ESP.getMaxFreeBlockSize() < DRAM_BLOCK) return false;
  stack_thunk_add_ref();
  stack_thunk_repaint();
  return true;
}
}
