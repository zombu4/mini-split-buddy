// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// test_sign.h - release statements (relsig.h) signed for the host tests with the TEST keys of test_keys/, through
// the openssl command line. TEST_KEY_DIR is passed by run.sh.
#pragma once
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include <unistd.h>
#include "relsig.h"

inline std::vector<uint8_t> testStatement(uint8_t target, uint32_t number, uint32_t length, const uint8_t *digest,
                                          const char *key = "TEST-ONLY-release.pem") {
  std::vector<uint8_t> s = {'M', 'S', 'B', 'R', 'E', 'L', '1', 0, target, relFlags(number), 0, 0};
  for (uint32_t v : {number, length})
    for (int i = 0; i < 4; i++) s.push_back(static_cast<uint8_t>(v >> 8 * i));
  s.insert(s.end(), digest, digest + 32);
  const char *dir = getenv("TMPDIR");
  std::string head = std::string(dir ? dir : "/tmp") + "/msb_head_" + std::to_string(getpid());
  FILE *f = fopen(head.c_str(), "wb");
  if (!f || fwrite(s.data(), 1, s.size(), f) != s.size() || fclose(f)) abort();
  const std::string command = "openssl dgst -sha256 -sign '" TEST_KEY_DIR "/" + std::string(key) + "' '" + head + "'";
  std::vector<uint8_t> der;
  FILE *out = popen(command.c_str(), "r");
  if (!out) abort();
  for (int c; (c = fgetc(out)) != EOF;) der.push_back(static_cast<uint8_t>(c));
  if (pclose(out) || der.size() < 8) abort();
  remove(head.c_str());
  // DER: 30 len 02 len r 02 len s; r and s as 32 bytes each.
  size_t at = 2;
  for (int part = 0; part < 2; part++) {
    size_t n = der[at + 1];
    size_t from = at + 2;
    at = from + n;
    while (n > 32) n--, from++;
    s.insert(s.end(), 32 - n, 0);
    s.insert(s.end(), der.begin() + from, der.begin() + from + n);
  }
  return s;
}
