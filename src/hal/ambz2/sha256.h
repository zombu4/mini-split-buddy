// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// sha256.h - SHA-256 and HMAC-SHA256 (FIPS 180-4, RFC 2104) in plain C++: the boot guard hashes a whole image before
// the SDK's libraries are initialised, and the host tests run the same code.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace ambz2ota {
class Sha256 {
 public:
  Sha256() { reset(); }
  void reset() {
    static const uint32_t INIT[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                     0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memcpy(h_, INIT, sizeof(h_));
    bytes_ = 0;
  }
  void add(const uint8_t *data, size_t n) {
    size_t have = bytes_ % 64;
    bytes_ += n;
    if (have) {
      const size_t take = 64 - have < n ? 64 - have : n;
      memcpy(buf_ + have, data, take);
      data += take;
      n -= take;
      if (have + take < 64) return;
      block(buf_);
    }
    for (; n >= 64; data += 64, n -= 64) block(data);
    if (n) memcpy(buf_, data, n);
  }
  void finish(uint8_t out[32]) {
    const uint64_t bits = bytes_ * 8;
    const uint8_t one = 0x80, zero = 0;
    add(&one, 1);
    while (bytes_ % 64 != 56) add(&zero, 1);
    uint8_t len[8];
    for (int i = 0; i < 8; i++) len[i] = static_cast<uint8_t>(bits >> (56 - 8 * i));
    add(len, 8);
    for (int i = 0; i < 32; i++) out[i] = static_cast<uint8_t>(h_[i / 4] >> (24 - 8 * (i % 4)));
  }

 private:
  static uint32_t rot(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
  void block(const uint8_t *p) {
    static const uint32_t K[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
      w[i] = static_cast<uint32_t>(p[4 * i]) << 24 | static_cast<uint32_t>(p[4 * i + 1]) << 16 |
             static_cast<uint32_t>(p[4 * i + 2]) << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; i++) {
      const uint32_t s0 = rot(w[i - 15], 7) ^ rot(w[i - 15], 18) ^ (w[i - 15] >> 3);
      const uint32_t s1 = rot(w[i - 2], 17) ^ rot(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3], e = h_[4], f = h_[5], g = h_[6], h = h_[7];
    for (int i = 0; i < 64; i++) {
      const uint32_t t1 = h + (rot(e, 6) ^ rot(e, 11) ^ rot(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
      const uint32_t t2 = (rot(a, 2) ^ rot(a, 13) ^ rot(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
      h = g;
      g = f;
      f = e;
      e = d + t1;
      d = c;
      c = b;
      b = a;
      a = t1 + t2;
    }
    h_[0] += a; h_[1] += b; h_[2] += c; h_[3] += d; h_[4] += e; h_[5] += f; h_[6] += g; h_[7] += h;
  }
  uint32_t h_[8];
  uint64_t bytes_;
  uint8_t buf_[64];
};

// HMAC-SHA256 with a 32 byte key.
class Hmac256 {
 public:
  void begin(const uint8_t key[32]) {
    uint8_t pad[64];
    for (int i = 0; i < 64; i++) pad[i] = static_cast<uint8_t>((i < 32 ? key[i] : 0) ^ 0x36);
    inner_.reset();
    inner_.add(pad, sizeof(pad));
    for (int i = 0; i < 64; i++) pad[i] ^= 0x36 ^ 0x5C;
    outer_.reset();
    outer_.add(pad, sizeof(pad));
  }
  void add(const uint8_t *data, size_t n) { inner_.add(data, n); }
  void finish(uint8_t out[32]) {
    uint8_t h[32];
    inner_.finish(h);
    outer_.add(h, sizeof(h));
    outer_.finish(out);
  }

 private:
  Sha256 inner_, outer_;
};
}
