// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// busyweb.h - what the web server of the signed ESP8266 build answers while an online check or install runs (and until
// the restart behind an install). The core restarts the dongle when an allocation by operator new fails (abi.cpp), and
// its web server and the handlers of web.cpp and apiv1.cpp allocate that way, so none of them sees a request then:
// the request is read and answered here, with buffers on the stack and nothing from the heap.
//   GET /api/v1/info                                  a short status, the members the update page reads
//   GET /update, /update.js, /common.js, /app.css     the update page itself, from flash
//   anything else                                     503
// The web login is asked for as usual (HTTP Basic). Free of the core, for the host tests. Texts are kept in flash: the
// main heap is what static RAM leaves.
#pragma once
#include <Arduino.h>
#include <cstring>
#include "jsonout.h"
#include "online.h"
#include "signing.h"
#include "version.h"

namespace busyweb {
const uint32_t FIRST_BYTE_MS = 300;   // a connection that sends nothing
const uint32_t REQUEST_MS = 500;      // a whole request head
const size_t REQUEST_MAX = 2048;      // bytes of a request head that are read
const size_t LINE = 192;              // of one of its lines; the rest of a longer one is skipped
const size_t INFO_BYTES = 1500;       // of the status document

struct Page {
  PGM_P path;
  PGM_P type;
  const uint8_t *data;
  size_t len;
};

struct Device {
  const char *name, *buildId;
  uint32_t sketchSize, flashSize;
  const char *user, *password;  // the web login, both "" without one
};

// The status: members of /api/v1/info with the names and types they have there.
inline void info(FixedOut &j, const Device &d) {
  j.add(PSTR("{\"name\":"));
  jsonQuoted(j, d.name);
  j.add(PSTR(",\"firmware\":\"" FW_VERSION "\",\"build_id\":"));
  jsonQuoted(j, d.buildId);
  j.add(PSTR(",\"copyright\":\"" FW_COPYRIGHT "\""));
  j.add(PSTR(",\"library_notice\":\"" FW_LIBRARY_NOTICE "\""));
  onlineStatusInfo(j);
  signingStatusInfo(j);
  j.add(PSTR(",\"sketch_size\":"));
  jsonNumber(j, d.sketchSize);
  j.add(PSTR(",\"flash_size\":"));
  jsonNumber(j, d.flashSize);
  j.add(PSTR("}"));
}

// "Basic " and the base64 of user:password, compared in a time that does not tell where they differ.
inline bool authorized(const char *given, const char *user, const char *password) {
  if (!user[0]) return true;
  static const char SET[] PROGMEM = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  auto digit = [](uint32_t n) { return static_cast<char>(pgm_read_byte(SET + (n & 63))); };
  char want[LINE];
  const size_t u = strlen(user), p = strlen(password), n = u + 1 + p;
  if (6 + (n + 2) / 3 * 4 >= sizeof(want)) return false;
  memcpy_P(want, PSTR("Basic "), 6);
  size_t at = 6;
  for (size_t i = 0; i < n; i += 3) {
    uint32_t bits = 0;
    for (size_t k = 0; k < 3; k++) {
      const size_t c = i + k;
      const char ch = c < u ? user[c] : c == u ? ':' : c < n ? password[c - u - 1] : 0;
      bits = bits << 8 | static_cast<uint8_t>(ch);
    }
    const size_t have = n - i;
    want[at++] = digit(bits >> 18);
    want[at++] = digit(bits >> 12);
    want[at++] = have > 1 ? digit(bits >> 6) : '=';
    want[at++] = have > 2 ? digit(bits) : '=';
  }
  if (strlen(given) != at) return false;
  uint8_t differ = 0;
  for (size_t i = 0; i < at; i++) differ |= static_cast<uint8_t>(given[i] ^ want[i]);
  return !differ;
}

struct Request {
  bool get = false;
  char path[48] = "";  // without the query; a longer one stays ""
  char authorization[LINE] = "";
};

// Reads the request line and the headers; false if they do not arrive in time.
template <class Client> bool read(Client &c, Request &r) {
  char line[LINE];
  size_t fill = 0, total = 0;
  bool first = true;
  const uint32_t start = millis();
  while (total < REQUEST_MAX) {
    if (millis() - start >= (total ? REQUEST_MS : FIRST_BYTE_MS)) return false;
    if (!c.available()) {
      if (!c.connected()) return false;
      delay(1);
      continue;
    }
    const int got = c.read();
    if (got < 0) continue;
    total++;
    if (got != '\n') {
      if (fill < sizeof(line) - 1) line[fill++] = static_cast<char>(got);
      continue;
    }
    if (fill && line[fill - 1] == '\r') fill--;
    line[fill] = 0;
    fill = 0;
    if (first) {
      first = false;
      r.get = !strncmp_P(line, PSTR("GET "), 4);
      const char *from = strchr(line, ' ');
      if (!from) return false;
      from++;
      const size_t n = strcspn(from, " ?");
      if (n < sizeof(r.path)) {
        memcpy(r.path, from, n);
        r.path[n] = 0;
      }
    } else if (!line[0]) {
      return true;
    } else {
      static const char NAME[] PROGMEM = "authorization:";
      size_t i = 0;
      char wanted;
      while ((wanted = static_cast<char>(pgm_read_byte(NAME + i))) && (line[i] | 0x20) == wanted) i++;
      if (wanted) continue;
      while (line[i] == ' ') i++;
      strcpy(r.authorization, line + i);
    }
  }
  return false;
}

// status, type and more may lie in flash.
template <class Client> void head(Client &c, PGM_P status, PGM_P type, size_t len, PGM_P more) {
  char code[32], kind[40], extra[64], text[256];
  strncpy_P(code, status, sizeof(code) - 1);
  strncpy_P(kind, type, sizeof(kind) - 1);
  strncpy_P(extra, more, sizeof(extra) - 1);
  code[sizeof(code) - 1] = kind[sizeof(kind) - 1] = extra[sizeof(extra) - 1] = 0;
  const int n = snprintf_P(text, sizeof(text),
                           PSTR("HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %lu\r\n%sCache-Control: no-store\r\n"
                                "Connection: close\r\n\r\n"),
                           code, kind, static_cast<unsigned long>(len), extra);
  c.write(reinterpret_cast<const uint8_t *>(text), static_cast<size_t>(n));
}

template <class Client> void json(Client &c, PGM_P status, const char *body) {
  const size_t n = strlen(body);
  head(c, status, PSTR("application/json"), n, PSTR(""));
  c.write(reinterpret_cast<const uint8_t *>(body), n);
}

// A refusal, whose body lies in flash.
template <class Client> void refuse(Client &c, PGM_P status, PGM_P body, PGM_P more) {
  const size_t n = strlen_P(body);
  head(c, status, PSTR("application/json"), n, more);
  c.write_P(body, n);
}

// One request on c, which the caller closes behind it. A page of the signed builds is gzipped.
template <class Client> void answer(Client &c, const Device &d, const Page *pages, size_t count) {
  Request r;
  if (!read(c, r)) return;
  if (!authorized(r.authorization, d.user, d.password)) {
    refuse(c, PSTR("401 Unauthorized"), PSTR("{\"ok\":false,\"error\":\"login required\"}"),
           PSTR("WWW-Authenticate: Basic realm=\"Login Required\"\r\n"));
    return;
  }
  if (r.get && !strcmp_P(r.path, PSTR("/api/v1/info"))) {
    char body[INFO_BYTES];
    FixedOut j(body, sizeof(body));
    info(j, d);
    if (!j.over()) {
      json(c, PSTR("200 OK"), body);
      return;
    }
  }
  for (size_t i = 0; r.get && i < count; i++) {
    if (strcmp_P(r.path, pages[i].path)) continue;
    head(c, PSTR("200 OK"), pages[i].type, pages[i].len, PSTR("Content-Encoding: gzip\r\n"));
    c.write_P(reinterpret_cast<PGM_P>(pages[i].data), pages[i].len);
    return;
  }
  refuse(c, PSTR("503 Service Unavailable"), PSTR("{\"ok\":false,\"error\":\"busy with an online update\"}"),
         PSTR("Retry-After: 2\r\n"));
}
}  // namespace busyweb
