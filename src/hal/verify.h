// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// verify.h - the ECDSA P-256 verification of release signatures (BearSSL's br_ecdsa_i15_vrfy_raw on both chips).
// Called through relsigVerify() (../relsig.h) only.
#pragma once
#include <cstdint>
#include "inline.h"

namespace hal::verify {
// 1: sig (r||s, 64 bytes) is key's signature of hash (32 bytes); 0: it is not; -1: no memory for the stack it needs.
HAL_INLINE int ecdsaP256(const uint8_t *key, const uint8_t *hash, const uint8_t *sig);
}

#include "verify_inl.h"
