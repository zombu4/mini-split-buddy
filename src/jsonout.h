// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// jsonout.h - where a JSON text is written to: a std::string, or a buffer of the caller's that no write allocates for
// (the status answered while an online update runs, busyweb.h). Both are written by the same code.
#pragma once
#include <Arduino.h>
#include <cstdint>
#include <cstdio>
#include <string>

struct StringOut {
  std::string &to;
  void add(const char *text) { to += text; }
};

// Text that does not fit is left out and over is set. Every text it takes may lie in flash (PSTR).
class FixedOut {
 public:
  FixedOut(char *to, size_t size) : to_(to), size_(size) { to_[0] = 0; }
  void add(PGM_P text) {
    for (;; text++) {
      const char c = static_cast<char>(pgm_read_byte(text));
      if (!c) return;
      put(c);
    }
  }
  size_t length() const { return length_; }
  bool over() const { return over_; }

 private:
  void put(char c) {
    if (length_ + 1 >= size_) {
      over_ = true;
      return;
    }
    to_[length_++] = c;
    to_[length_] = 0;
  }
  char *to_;
  size_t size_, length_ = 0;
  bool over_ = false;
};

// A string in quotes; control characters are left out.
template <class Out> void jsonQuoted(Out &j, const char *s) {
  j.add("\"");
  for (; *s; s++) {
    if (static_cast<unsigned char>(*s) < 0x20) continue;
    const char plain[2] = {*s, 0};
    if (*s == '"' || *s == '\\') j.add("\\");
    j.add(plain);
  }
  j.add("\"");
}

template <class Out> void jsonNumber(Out &j, uint32_t n) {
  char text[12];
  snprintf(text, sizeof(text), "%lu", static_cast<unsigned long>(n));
  j.add(text);
}
