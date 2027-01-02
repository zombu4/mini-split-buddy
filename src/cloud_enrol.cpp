// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// cloud_enrol.cpp - see cloud_enrol.h.
#include "cloud_enrol.h"
#include "api_core.h"
#include "cloud_id.h"
#include <cstdio>
#include <cstring>

size_t cloudEnrolRequest(char *buf, size_t cap, const char *host, const char *id, const uint8_t secret[32],
                         const char *token) {
  char secretHex[65];
  cloudHex(secret, 32, secretHex);
  static const char BODY[] = "{\"v\":2,\"id\":\"%s\",\"secret\":\"%s\",\"token\":\"%s\"}";
  const int body = snprintf(nullptr, 0, BODY, id, secretHex, token);
  const int head = snprintf(buf, cap,
                            "POST /dongle/v1/enrol HTTP/1.1\r\nHost: %s\r\nContent-Type: application/json\r\n"
                            "Content-Length: %d\r\nConnection: close\r\n\r\n",
                            host, body);
  if (body < 0 || head < 0 || static_cast<size_t>(head) + body + 1 > cap) return 0;
  snprintf(buf + head, cap - head, BODY, id, secretHex, token);
  return head + body;
}

// True if the line that starts at p is the header name (lower case, with its colon).
static bool header(const char *p, size_t n, const char *name) {
  for (; *name; name++, p++, n--) {
    if (!n) return false;
    char c = *p;
    if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    if (c != *name) return false;
  }
  return true;
}

// The characters of a user name (design 6.1): letters, digits, dot, underscore, hyphen.
static bool accountName(const std::string &s) {
  if (s.empty() || s.size() > 32) return false;
  for (const char c : s)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-'))
      return false;
  return true;
}

bool cloudEnrolParse(const char *resp, size_t n, EnrolAnswer &out) {
  memset(&out, 0, sizeof(out));
  // "HTTP/1.x 200"
  if (n < 12 || memcmp(resp, "HTTP/1.", 7) || memcmp(resp + 8, " 200", 4)) return false;
  size_t body = 0;
  long length = -1;  // of Content-Length, -1 none
  for (size_t i = 0; i + 1 < n; i++) {
    if (resp[i] != '\r' || resp[i + 1] != '\n') continue;
    const size_t line = i + 2;
    if (line + 1 < n && resp[line] == '\r' && resp[line + 1] == '\n') {
      body = line + 2;
      break;
    }
    if (line < n && header(resp + line, n - line, "content-length:")) {
      size_t at = line + 15;
      while (at < n && resp[at] == ' ') at++;
      for (length = 0; at < n && resp[at] >= '0' && resp[at] <= '9' && length < 100000; at++)
        length = length * 10 + (resp[at] - '0');
    }
  }
  if (!body || length > static_cast<long>(n - body)) return false;
  const std::string json(resp + body, length < 0 ? n - body : static_cast<size_t>(length));
  std::vector<JsonField> fields;
  std::string err;
  if (!apiParseObject(json.c_str(), fields, err, 8)) return false;
  std::string state, account, reason;
  for (const JsonField &f : fields) {
    if (f.type != J_STRING) continue;
    if (f.key == "state") state = f.value;
    else if (f.key == "account") account = f.value;
    else if (f.key == "reason") reason = f.value;
  }
  if (state == "done") {
    if (!accountName(account)) return false;
    out.state = ENROL_DONE;
    memcpy(out.account, account.c_str(), account.size());
  } else if (state == "refused") {
    out.state = ENROL_REFUSED;
    out.reason = reason == "used" ? ENROL_USED
                 : reason == "expired" ? ENROL_EXPIRED
                 : reason == "busy" ? ENROL_BUSY
                                    : ENROL_UNKNOWN;
  } else if (state != "waiting") {
    return false;
  }
  return true;
}

uint32_t cloudEnrolDelayMs(bool answered, uint8_t failures) {
  if (answered || failures <= 1) return 15000;
  return failures == 2 ? 30000 : failures == 3 ? 60000 : 120000;
}
