// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// AmebaZ2 side of ../verify.h. It runs on the caller's stack: the main task has 8192 bytes
// (cores/realtek-amb/arduino/src/main.cpp).
#pragma once
#if __has_include(<bearssl/bearssl_ec.h>)
#include <bearssl/bearssl_ec.h>
#else
#include <bearssl_ec.h>
#endif

namespace hal::verify {
HAL_INLINE int ecdsaP256(const uint8_t *key, const uint8_t *hash, const uint8_t *sig) {
  br_ec_public_key pk;
  pk.curve = BR_EC_secp256r1;
  pk.q = const_cast<uint8_t *>(key);
  pk.qlen = 65;
  return br_ecdsa_i15_vrfy_raw(&br_ec_p256_m15, hash, 32, &pk, sig, 64) == 1 ? 1 : 0;
}
}
