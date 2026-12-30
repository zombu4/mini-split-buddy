// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// p256_verify.h - br_ec_all_m15 with a muladd for P-256 that takes less stack (p256_verify.c).
#pragma once
#include <bearssl/bearssl_ec.h>

#ifdef __cplusplus
extern "C" {
#endif
const br_ec_impl *msb_ec_low_stack(void);
#ifdef __cplusplus
}
#endif
