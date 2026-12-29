// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// StackThunk.h stub for the host-side tests: the reference count of the core's second stack (StackThunk.cpp) and a
// thunk that calls straight through.
#pragma once
#include <cstdint>

inline int fakeThunkRefs = 0;
inline int fakeThunkRepaints = 0;
inline void stack_thunk_repaint() { fakeThunkRepaints++; }
inline uint32_t stack_thunk_get_refcnt() { return fakeThunkRefs; }
inline void stack_thunk_add_ref() { fakeThunkRefs++; }
inline void stack_thunk_del_ref() { fakeThunkRefs--; }

#define make_stack_thunk(name) \
  int thunk_##name(const uint8_t *a, const uint8_t *b, const uint8_t *c) { return name(a, b, c); }
