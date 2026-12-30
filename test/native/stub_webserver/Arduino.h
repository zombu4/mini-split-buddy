// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Arduino.h for test_webparser.cpp: the String calls of the request parser (lib/MsbWebServer)
// and a clock that only waiting moves.
#pragma once
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

#define PROGMEM
#define F(x) (x)
#define FPSTR(x) (x)
#define PSTR(x) (x)
#define log_v(...) do {} while (0)
#define log_e(...) do {} while (0)
#define log_w(...) do {} while (0)

typedef bool boolean;

inline uint32_t fake_ms = 0;
inline uint32_t millis() { return fake_ms; }
inline void yield() { fake_ms++; }
inline void delay(uint32_t ms) { fake_ms += ms; }

class String {
 public:
  std::string s;
  String() {}
  String(const char *c) : s(c ? c : "") {}
  String(const std::string &c) : s(c) {}
  const char *c_str() const { return s.c_str(); }
  size_t length() const { return s.size(); }
  bool isEmpty() const { return s.empty(); }
  void clear() { s.clear(); }
  bool reserve(size_t n) { s.reserve(n); return true; }
  char operator[](size_t i) const { return i < s.size() ? s[i] : 0; }
  char charAt(size_t i) const { return (*this)[i]; }
  bool concat(char c) { s += c; return true; }
  String &operator+=(char c) { s += c; return *this; }
  String &operator+=(const char *c) { s += c; return *this; }
  String &operator+=(const String &o) { s += o.s; return *this; }
  bool operator==(const char *c) const { return s == c; }
  bool operator==(const String &o) const { return s == o.s; }
  bool operator!=(const char *c) const { return s != c; }
  bool operator!=(const String &o) const { return s != o.s; }
  int indexOf(char c, size_t from = 0) const {
    const size_t at = s.find(c, from);
    return at == std::string::npos ? -1 : static_cast<int>(at);
  }
  String substring(size_t from, size_t to = std::string::npos) const {
    if (to > s.size()) to = s.size();
    if (from > to) from = to;
    return String(s.substr(from, to - from));
  }
  bool startsWith(const String &o) const { return s.compare(0, o.s.size(), o.s) == 0; }
  bool equalsIgnoreCase(const String &o) const {
    if (s.size() != o.s.size()) return false;
    for (size_t i = 0; i < s.size(); i++)
      if (tolower(static_cast<unsigned char>(s[i])) != tolower(static_cast<unsigned char>(o.s[i]))) return false;
    return true;
  }
  long toInt() const { return atol(s.c_str()); }
  void trim() {
    const size_t a = s.find_first_not_of(" \t\r\n\f\v");
    s = a == std::string::npos ? std::string() : s.substr(a, s.find_last_not_of(" \t\r\n\f\v") - a + 1);
  }
  void replace(const String &old, const String &with) {
    for (size_t at = s.find(old.s); at != std::string::npos; at = s.find(old.s, at + with.s.size()))
      s.replace(at, old.s.size(), with.s);
  }
};
inline String operator+(const char *a, const String &b) { return String(a + b.s); }
inline String operator+(const String &a, const char *b) { return String(a.s + b); }
