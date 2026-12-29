// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// relsig.h - release versions and the signed statement a release file carries (design 23.2). One parser for the
// running version, the tags and the signing tool (tools/relsign.py follows it), one reader of the statement, and
// relsigVerify(), the only way to the signature verifier. Host-testable.
//
// The statement, 116 bytes, numbers little endian:
//   0  "MSBREL1\0"     8 target     9 flags (bit 0 pre-release, bit 1 test)     10 two zero bytes
//   12 release number  16 length of the covered bytes                            20 SHA-256 digest
//   52 ECDSA P-256 signature r||s over the SHA-256 of bytes 0..51
// What the digest covers depends on the carrier (imagecheck.cpp, hal/ambz2/ota_slot.h).
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#if __has_include(<bearssl/bearssl_hash.h>)
#include <bearssl/bearssl_hash.h>
#else
#include <bearssl_hash.h>
#endif
#include "hal/verify.h"

static const size_t RELSIG_SIZE = 116, RELSIG_SIGNED = 52;
static const uint8_t REL_TARGET_ESP4M = 1, REL_TARGET_RTL = 2, REL_TARGET_SELFTEST = 0xF2;
static const uint8_t REL_PRERELEASE = 1, REL_TEST = 2;
static const uint8_t REL_PRE_FINAL = 0xFF;  // the low byte of a full release's number

// A version "X.Y.Z" (full release), "X.Y.Z-rcN" (pre-release, N 1..254) or "X.Y.Z-<name>" (test build): X up to 99,
// Y and Z up to 255, no leading zeros. number is X<<24 | Y<<16 | Z<<8 | pre, pre 0xFF, N or 0.
struct RelVersion {
  bool ok;
  uint32_t number;
};

// The parser is written in single-return constexpr functions: the RTL8720CF toolchain builds with C++11.
constexpr bool relDigit(char c) { return c >= '0' && c <= '9'; }

// A number read so far: its value and the position behind it; ok false stops the parse.
struct RelPart {
  bool ok;
  uint32_t value;
  size_t end;
};

constexpr RelPart relDigits(const char *s, size_t at, uint32_t max, uint32_t v) {
  return !relDigit(s[at]) ? RelPart{true, v, at}
         : v * 10 + static_cast<uint32_t>(s[at] - '0') > max
             ? RelPart{false, 0, at}
             : relDigits(s, at + 1, max, v * 10 + static_cast<uint32_t>(s[at] - '0'));
}

// One number without a leading zero, at most max, from position at.
constexpr RelPart relNumber(const char *s, size_t at, uint32_t max) {
  return !relDigit(s[at]) || (s[at] == '0' && relDigit(s[at + 1])) ? RelPart{false, 0, at} : relDigits(s, at, max, 0);
}

// The characters a test build's name may have, to the end of the string.
constexpr bool relName(const char *s) {
  return !*s ? true
             : (relDigit(*s) || (*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || *s == '.' || *s == '-' ||
                *s == '_') &&
                   relName(s + 1);
}

constexpr RelVersion relMake(uint32_t major, uint32_t minor, uint32_t patch, uint32_t pre) {
  return RelVersion{true, major << 24 | minor << 16 | patch << 8 | pre};
}

constexpr RelVersion relCandidate(uint32_t major, uint32_t minor, uint32_t patch, const char *s, RelPart pre) {
  return pre.ok && pre.value && !s[pre.end] ? relMake(major, minor, patch, pre.value) : RelVersion{false, 0};
}

// What follows X.Y.Z, from position at.
constexpr RelVersion relSuffix(uint32_t major, uint32_t minor, uint32_t patch, const char *s, size_t at) {
  return !s[at] ? relMake(major, minor, patch, REL_PRE_FINAL)
         : s[at] != '-' || !s[at + 1] ? RelVersion{false, 0}
         : s[at + 1] == 'r' && s[at + 2] == 'c' && relDigit(s[at + 3])
             ? relCandidate(major, minor, patch, s, relNumber(s, at + 3, 254))
         : relName(s + at + 1) ? relMake(major, minor, patch, 0)
                               : RelVersion{false, 0};
}

constexpr RelVersion relPatch(uint32_t major, uint32_t minor, const char *s, RelPart patch) {
  return patch.ok ? relSuffix(major, minor, patch.value, s, patch.end) : RelVersion{false, 0};
}

constexpr RelVersion relMinor(uint32_t major, const char *s, RelPart minor) {
  return minor.ok && s[minor.end] == '.' ? relPatch(major, minor.value, s, relNumber(s, minor.end + 1, 255))
                                         : RelVersion{false, 0};
}

constexpr RelVersion relMajor(const char *s, RelPart major) {
  return major.ok && s[major.end] == '.' ? relMinor(major.value, s, relNumber(s, major.end + 1, 255))
                                         : RelVersion{false, 0};
}

constexpr RelVersion relVersion(const char *s) { return relMajor(s, relNumber(s, 0, 99)); }

// The statement's flags for a release number.
constexpr uint8_t relFlags(uint32_t number) {
  return (number & 0xFF) == REL_PRE_FINAL ? 0 : (number & 0xFF) ? REL_PRERELEASE : REL_TEST;
}

struct RelStatement {
  uint8_t target = 0, flags = 0;
  uint32_t number = 0, length = 0;
  uint8_t digest[32] = {0};
};

inline uint32_t relLe32(const uint8_t *p) {
  return p[0] | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
         static_cast<uint32_t>(p[3]) << 24;
}

// The fields of raw; false if it is not a statement or its flags do not agree with its number. Says nothing about
// who signed it.
inline bool relsigParse(const uint8_t *raw, RelStatement &out) {
  if (memcmp(raw, "MSBREL1", 8) || raw[10] || raw[11]) return false;
  out.target = raw[8];
  out.flags = raw[9];
  out.number = relLe32(raw + 12);
  out.length = relLe32(raw + 16);
  memcpy(out.digest, raw + 20, 32);
  return out.flags == relFlags(out.number);
}

// nullptr if raw's signature is the one of key (a 65 byte uncompressed P-256 point), else why it is refused.
inline const char *relsigVerify(const uint8_t *raw, const uint8_t *key) {
  br_sha256_context sha;
  uint8_t hash[32];
  br_sha256_init(&sha);
  br_sha256_update(&sha, raw, RELSIG_SIGNED);
  br_sha256_out(&sha, hash);
  const int ok = hal::verify::ecdsaP256(key, hash, raw + RELSIG_SIGNED);
  if (ok < 0) return "not enough memory to verify the signature";
  return ok == 1 ? nullptr : "the signature does not verify";
}

// Signed by the release key or by the backup key.
inline const char *relsigVerifyEither(const uint8_t *raw, const uint8_t *release, const uint8_t *backup) {
  const char *why = relsigVerify(raw, release);
  return why ? relsigVerify(raw, backup) : nullptr;
}

// What a statement has to meet on one path, apart from its signature and digest.
struct RelRules {
  uint8_t target = 0;
  bool required = true;    // "Require signed firmware"; off: no statement is asked for (signing.h)
  bool online = false;     // downloaded by the dongle itself
  bool testbuild = false;  // a manual upload with ?testbuild=1
  bool offerPre = false;   // "Offer pre-releases" is on
  uint32_t running = 0;    // number of the running release; 0: no number rule (check-only)
  uint32_t expect = 0;     // online: the number of the tag the file came from
};

inline const char *relRefusal(const RelStatement &s, const RelRules &r) {
  if (s.target != r.target) return "this release file is for another kind of dongle";
  if (s.flags & REL_TEST) {
    if (r.online) return "a test build is not installed online";
    if (!r.testbuild) return "a test build is installed only with ?testbuild=1";
  }
  if ((s.flags & REL_PRERELEASE) && r.online && !r.offerPre) return "a pre-release, and \"Offer pre-releases\" is off";
  if (s.number < r.running) return "older than the running firmware";
  if (r.online && s.number <= r.running) return "not newer than the running firmware";
  if (r.online && s.number != r.expect) return "the file does not match the release it was offered as";
  return nullptr;
}
