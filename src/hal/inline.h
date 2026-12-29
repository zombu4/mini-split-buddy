// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// inline.h - the hardware abstraction layer (src/hal/) is chosen at compile time: each header here declares one
// interface as free functions in namespace hal and includes the platform's definitions (*_inl.h, *_types.h) by file
// name alone; what is too large to inline lives in the platform's *.cpp files. The platform is the directory
// src/hal/<platform>/, chosen in one place, the environment in platformio.ini: -Isrc/hal/<platform> in build_flags for
// the headers and build_src_filter for the sources. No virtual calls and no function pointers: a wrapper costs the same
// as the call it wraps.
#pragma once
#define HAL_INLINE inline __attribute__((always_inline))
