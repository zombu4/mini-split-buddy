// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// cloud_id.h - what the cloud link derives from the chip and reads from a person: the MAC login name (from the factory
// MAC; a secret made by this firmware logs in under a random id instead, cloudprefs.h) and the link line that the
// website's "Add a dongle" and "Sign up" give, with the server to connect to and the one time token. Free of the Arduino
// core, so that the host tests compile it as it is.
#pragma once
#include <cstddef>
#include <cstdint>

// The factory MAC from the eFuse words at 0x3ff00050 (w0), 0x3ff00054 (w1) and 0x3ff0005c (w3), by the rule of
// esptool's read_mac. False where esptool refuses (an unknown vendor prefix).
bool cloudMacFromWords(uint32_t w0, uint32_t w1, uint32_t w3, uint8_t mac[6]);

// The first 16 bytes of SHA-256("msb-dongle-v1" + the 6 MAC bytes), 32 lowercase hex characters.
void cloudLoginName(const uint8_t mac[6], char out[33]);

// The n bytes at data as 2n lowercase hex characters and a NUL.
void cloudHex(const uint8_t *data, size_t n, char *out);

// The token of a link line: 16 random bytes as 26 characters of RFC 4648 base32 (A-Z, 2-7) without padding, the first
// byte's top bits first; the last character's two lowest bits are zero.
const size_t CLOUD_TOKEN_BYTES = 16;
const size_t CLOUD_TOKEN_CHARS = 26;
// The 26 characters of a token, upper case, and a NUL.
void cloudTokenText(const uint8_t token[CLOUD_TOKEN_BYTES], char out[CLOUD_TOKEN_CHARS + 1]);

// A P-256 public key in DER (SubjectPublicKeyInfo, uncompressed point).
const size_t CLOUD_KEY_DER = 91;
const size_t CLOUD_NAME_MAX = 64;       // a server name
const size_t CLOUD_LINE_MAX = 400;      // a link line; the longest is 358 characters

// A server and a token as a link line names them. keyLen[1] is 0 where the line has no spare.
struct CloudServer {
  char name[CLOUD_NAME_MAX + 1];
  uint16_t brokerPort, enrolPort;
  uint8_t keyLen[2];
  uint8_t key[2][CLOUD_KEY_DER];
  uint8_t token[CLOUD_TOKEN_BYTES];
};

// msb2;<name>;<broker port>;<sign-up port>;<key>;<spare>;<token>: seven parts, the spare empty where the server has
// none, white space around the line dropped, the token in either case. nullptr: out is filled in. Else why the line is
// refused, and out is not to be used.
const char *cloudLineParse(const char *line, CloudServer &out);
