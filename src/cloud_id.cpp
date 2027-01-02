// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// cloud_id.cpp - see cloud_id.h.
#include "cloud_id.h"
#include <bearssl/bearssl_hash.h>
#include <cstring>

static const char ALPHABET[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";  // RFC 4648 base32

bool cloudMacFromWords(uint32_t w0, uint32_t w1, uint32_t w3, uint8_t mac[6]) {
  if (w3 != 0) {
    mac[0] = w3 >> 16;
    mac[1] = w3 >> 8;
    mac[2] = w3;
  } else if (((w1 >> 16) & 0xff) == 0) {
    mac[0] = 0x18;
    mac[1] = 0xfe;
    mac[2] = 0x34;
  } else if (((w1 >> 16) & 0xff) == 1) {
    mac[0] = 0xac;
    mac[1] = 0xd0;
    mac[2] = 0x74;
  } else {
    return false;
  }
  mac[3] = w1 >> 8;
  mac[4] = w1;
  mac[5] = w0 >> 24;
  return true;
}

void cloudHex(const uint8_t *data, size_t n, char *out) {
  static const char DIGITS[] = "0123456789abcdef";
  for (size_t i = 0; i < n; i++) {
    *out++ = DIGITS[data[i] >> 4];
    *out++ = DIGITS[data[i] & 15];
  }
  *out = 0;
}

static void sha256(const void *data, size_t n, uint8_t out[32]) {
  br_sha256_context c;
  br_sha256_init(&c);
  br_sha256_update(&c, data, n);
  br_sha256_out(&c, out);
}

void cloudLoginName(const uint8_t mac[6], char out[33]) {
  uint8_t text[13 + 6];
  memcpy(text, "msb-dongle-v1", 13);
  memcpy(text + 13, mac, 6);
  uint8_t digest[32];
  sha256(text, sizeof(text), digest);
  cloudHex(digest, 16, out);
}

void cloudTokenText(const uint8_t token[CLOUD_TOKEN_BYTES], char out[CLOUD_TOKEN_CHARS + 1]) {
  uint32_t bits = 0;
  int held = 0;
  size_t at = 0;
  for (size_t i = 0; i < CLOUD_TOKEN_BYTES; i++) {
    bits = bits << 8 | token[i];
    held += 8;
    while (held >= 5) {
      held -= 5;
      out[at++] = ALPHABET[(bits >> held) & 31];
    }
  }
  // 128 bits leave 3 over: they are the last character's top bits, the 2 below them zero.
  out[at++] = ALPHABET[(bits << (5 - held)) & 31];
  out[at] = 0;
}

// ---------------------------------------------------------------- the link line
namespace {

bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

// The value of one base64 character, -1 for any other.
int sextet(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  return c == '+' ? 62 : c == '/' ? 63 : -1;
}

// The n characters at p are the base64 of one P-256 public key in DER: 91 bytes, 124 characters that end in "==".
bool parseKey(const char *p, size_t n, uint8_t out[CLOUD_KEY_DER]) {
  // SubjectPublicKeyInfo of an EC key on secp256r1, up to the point's first byte (04, uncompressed).
  static const uint8_t HEAD[27] = {0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02, 0x01, 0x06,
                                   0x08, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x03, 0x01, 0x07, 0x03, 0x42, 0x00, 0x04};
  if (n != 124 || p[122] != '=' || p[123] != '=') return false;
  uint32_t bits = 0;
  int held = 0;
  size_t made = 0;
  for (size_t i = 0; i < 122; i++) {
    const int v = sextet(p[i]);
    if (v < 0) return false;
    bits = bits << 6 | v;
    held += 6;
    if (held >= 8) {
      held -= 8;
      if (made >= CLOUD_KEY_DER) return false;
      out[made++] = bits >> held;
    }
  }
  return made == CLOUD_KEY_DER && !memcmp(out, HEAD, sizeof(HEAD));
}

// The n characters at p are a token: 26 of base32 in either case whose two spare bits are zero.
bool parseToken(const char *p, size_t n, uint8_t out[CLOUD_TOKEN_BYTES]) {
  if (n != CLOUD_TOKEN_CHARS) return false;
  uint32_t bits = 0;
  int held = 0;
  size_t made = 0;
  for (size_t i = 0; i < n; i++) {
    char c = p[i];
    if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
    const char *found = c ? strchr(ALPHABET, c) : nullptr;
    if (!found) return false;
    bits = bits << 5 | static_cast<uint32_t>(found - ALPHABET);
    held += 5;
    if (held >= 8) {
      held -= 8;
      out[made++] = bits >> held;
    }
  }
  return !(bits & ((1u << held) - 1));
}

bool parsePort(const char *p, size_t n, uint16_t &out) {
  uint32_t value = 0;
  if (!n || n > 5) return false;
  for (size_t i = 0; i < n; i++) {
    if (p[i] < '0' || p[i] > '9') return false;
    value = value * 10 + (p[i] - '0');
  }
  if (!value || value > 65535) return false;
  out = value;
  return true;
}

// Letters, digits, dots and hyphens, and not an address: the server routes by name, so an address cannot work. A name
// whose last part is all digits reads as an address.
bool parseName(const char *p, size_t n, char out[CLOUD_NAME_MAX + 1]) {
  if (!n || n > CLOUD_NAME_MAX) return false;
  bool lastPartDigits = true;
  for (size_t i = 0; i < n; i++) {
    const char c = p[i];
    const bool digit = c >= '0' && c <= '9';
    const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    if (!digit && !letter && c != '.' && c != '-') return false;
    if (c == '.') lastPartDigits = i + 1 < n ? true : lastPartDigits;
    else if (!digit) lastPartDigits = false;
  }
  if (lastPartDigits || p[0] == '.' || p[0] == '-') return false;
  memcpy(out, p, n);
  out[n] = 0;
  return true;
}
}  // namespace

const char *cloudLineParse(const char *line, CloudServer &out) {
  memset(&out, 0, sizeof(out));
  while (space(*line)) line++;
  size_t n = strlen(line);
  while (n && space(line[n - 1])) n--;
  if (n > CLOUD_LINE_MAX) return "the line is longer than 400 characters";
  for (size_t i = 0; i < n; i++)
    if (space(line[i])) return "the line has a space or a line break inside: paste it in one piece";
  // The parts between the semicolons.
  const char *part[7];
  size_t length[7], parts = 0, start = 0;
  for (size_t i = 0; i <= n; i++) {
    if (i < n && line[i] != ';') continue;
    if (parts == 7) return "the line has too many parts";
    part[parts] = line + start;
    length[parts++] = i - start;
    start = i + 1;
  }
  if (parts < 1 || length[0] != 4 || memcmp(part[0], "msb2", 4))
    return "not a link line: copy the line that Add a dongle shows, it starts with msb2;";
  if (parts < 7) return "the line is cut short: copy it whole";
  if (!parseName(part[1], length[1], out.name)) return "the server name must be a host name of at most 64 characters";
  if (!parsePort(part[2], length[2], out.brokerPort) || !parsePort(part[3], length[3], out.enrolPort))
    return "a port must be a number from 1 to 65535";
  if (!parseKey(part[4], length[4], out.key[0])) return "the server key is not a P-256 public key";
  out.keyLen[0] = CLOUD_KEY_DER;
  if (length[5]) {
    if (!parseKey(part[5], length[5], out.key[1])) return "the spare key is not a P-256 public key";
    out.keyLen[1] = CLOUD_KEY_DER;
  }
  if (!parseToken(part[6], length[6], out.token)) return "the line's last part is damaged: copy the line whole";
  return nullptr;
}
