// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// cloud_enrol.h - the one request a dongle makes with the token of a link line: POST /dongle/v1/enrol over the pinned
// TLS connection, its answer, and how long to wait for the next attempt. No network and no Arduino core here.
#pragma once
#include <cstddef>
#include <cstdint>

const size_t CLOUD_ENROL_MAX = 512;  // the request and the answer, at the most

// The whole request into buf: its length, 0 if it does not fit cap. host: the server name; id: the login name (32 hex);
// token: the link line's 26 characters. No NUL is added to the count.
size_t cloudEnrolRequest(char *buf, size_t cap, const char *host, const char *id, const uint8_t secret[32],
                         const char *token);

enum : uint8_t { ENROL_WAITING, ENROL_DONE, ENROL_REFUSED };
// Why the server refused the token. A reason this firmware does not know is read as ENROL_UNKNOWN.
enum : uint8_t { ENROL_UNKNOWN, ENROL_USED, ENROL_EXPIRED, ENROL_BUSY };

struct EnrolAnswer {
  uint8_t state;     // ENROL_WAITING, ENROL_DONE, ENROL_REFUSED
  uint8_t reason;    // with ENROL_REFUSED
  char account[33];  // with ENROL_DONE, else ""
};
// The answer as read from the connection, headers included. False: try again (not status 200, cut short, not the JSON
// object, an unknown state, or done without an account).
bool cloudEnrolParse(const char *resp, size_t n, EnrolAnswer &out);

// The wait from the end of an attempt: 15 s after any answer of the server; after none, 15, 30, 60 and then 120 s,
// failures counting the attempts without an answer in a row (1 for the first).
uint32_t cloudEnrolDelayMs(bool answered, uint8_t failures);
