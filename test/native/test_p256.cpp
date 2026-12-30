// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// test_p256.cpp - the P-256 muladd of src/hal/esp8266/p256_verify.c against BearSSL's br_ec_p256_m15, and signatures of
// the openssl command line tool checked through it. Argument: a directory for scratch files.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <bearssl.h>
#include "p256_verify.h"
#include "test_keys/test_release_key.h"

static int checks = 0, fails = 0;
static void expect(bool ok, const char *what) {
  checks++;
  if (!ok) {
    fails++;
    printf("FAIL %s\n", what);
  }
}

static uint64_t state = 0x9E3779B97F4A7C15ull;
static uint8_t byte() {
  state ^= state << 13;
  state ^= state >> 7;
  state ^= state << 17;
  return static_cast<uint8_t>(state >> 24);
}
// A scalar below the curve order (its top byte is below 0xFF).
static void scalar(uint8_t *x) {
  for (int i = 0; i < 32; i++) x[i] = byte();
  x[0] &= 0x7F;
}
static void number(uint8_t *x, unsigned v) {
  memset(x, 0, 32);
  x[30] = v >> 8;
  x[31] = v;
}

static const br_ec_impl *low;

// Both codes on the same input: the same verdict, and the same point where the verdict is good.
static void same(const uint8_t *A, const uint8_t *B, const uint8_t *x, const uint8_t *y, const char *what) {
  uint8_t a[65], b[65];
  memcpy(a, A, 65);
  memcpy(b, A, 65);
  const uint32_t want = br_ec_p256_m15.muladd(a, B, 65, x, 32, y, 32, BR_EC_secp256r1);
  const uint32_t got = low->muladd(b, B, 65, x, 32, y, 32, BR_EC_secp256r1);
  expect(want == got && (!want || memcmp(a, b, 65) == 0), what);
}

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  low = msb_ec_low_stack();
  expect(low->supported_curves == br_ec_all_m15.supported_curves, "the same curves are offered");
  size_t n = 0, m = 0;
  expect(low->order(BR_EC_secp256r1, &n) == br_ec_all_m15.order(BR_EC_secp256r1, &m) && n == m, "order");
  expect(low->generator(BR_EC_secp256r1, &n) == br_ec_all_m15.generator(BR_EC_secp256r1, &m), "generator");
  const uint8_t *G = br_ec_p256_m15.generator(BR_EC_secp256r1, &n);

  uint8_t x[32], y[32], k[32], A[65], B[65];
  for (int i = 0; i < 400; i++) {
    scalar(k);
    br_ec_p256_m15.mulgen(A, k, 32, BR_EC_secp256r1);
    scalar(k);
    br_ec_p256_m15.mulgen(B, k, 32, BR_EC_secp256r1);
    scalar(x);
    scalar(y);
    same(A, nullptr, x, y, "x*A + y*G");
    same(A, B, x, y, "x*A + y*B");
  }
  // Small scalars, zero among them, and the two special cases of the last addition.
  for (unsigned u = 0; u < 4; u++)
    for (unsigned v = 0; v < 4; v++) {
      number(x, u);
      number(y, v);
      same(G, nullptr, x, y, "small scalars");
    }
  number(x, 5);
  same(G, nullptr, x, x, "the two points equal");
  uint8_t minus[32];
  const uint8_t *order = br_ec_p256_m15.order(BR_EC_secp256r1, &n);
  int borrow = 0;
  for (int i = 31; i >= 0; i--) {
    const int d = order[i] - x[i] - borrow;
    borrow = d < 0;
    minus[i] = static_cast<uint8_t>(d);
  }
  same(G, nullptr, x, minus, "the sum is the point at infinity");
  // Points that are not on the curve.
  br_ec_p256_m15.mulgen(A, x, 32, BR_EC_secp256r1);
  for (int at : {0, 1, 32, 33, 64}) {
    memcpy(B, A, 65);
    B[at] ^= 1;
    same(B, nullptr, x, x, "a damaged point");
    same(A, B, x, x, "a damaged second point");
  }
  memset(B, 0xFF, 65);
  B[0] = 4;
  same(B, nullptr, x, x, "coordinates above the modulus");

  // Signatures of another implementation, through the verifier the handshake calls.
  const std::string dir = argv[1], msg = dir + "/p256.msg", sig = dir + "/p256.sig";
  const std::string key = std::string(TEST_KEY_DIR) + "/TEST-ONLY-release.pem";
  for (int i = 0; i < 40; i++) {
    uint8_t data[48], hash[32], asn1[80];
    for (uint8_t &d : data) d = byte();
    FILE *f = fopen(msg.c_str(), "wb");
    fwrite(data, 1, sizeof(data), f);
    fclose(f);
    const std::string command = "openssl dgst -sha256 -sign '" + key + "' -out '" + sig + "' '" + msg + "'";
    if (system(command.c_str()) != 0) return 2;
    f = fopen(sig.c_str(), "rb");
    const size_t len = fread(asn1, 1, sizeof(asn1), f);
    fclose(f);
    br_sha256_context sha;
    br_sha256_init(&sha);
    br_sha256_update(&sha, data, sizeof(data));
    br_sha256_out(&sha, hash);
    br_ec_public_key pk = {BR_EC_secp256r1, const_cast<uint8_t *>(RELSIG_RELEASE_KEY), 65};
    expect(br_ecdsa_i15_vrfy_asn1(low, hash, 32, &pk, asn1, len) == 1, "a good signature is taken");
    hash[i % 32] ^= 1;
    expect(br_ecdsa_i15_vrfy_asn1(low, hash, 32, &pk, asn1, len) == 0, "another hash is refused");
    hash[i % 32] ^= 1;
    asn1[len - 1 - i % 16] ^= 1;
    expect(br_ecdsa_i15_vrfy_asn1(low, hash, 32, &pk, asn1, len) == 0, "a changed signature is refused");
  }
  remove(msg.c_str());
  remove(sig.c_str());
  printf("P-256 verification: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
