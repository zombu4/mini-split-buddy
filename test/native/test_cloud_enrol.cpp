// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of the sign-up request, its answer and the waits (src/cloud_enrol.cpp).
#include <cstdio>
#include <cstring>
#include <string>
#include "cloud_enrol.h"

static int fails = 0, checks = 0;
static void expect(bool ok, const char *what) { checks++; if (!ok) { fails++; printf("FAIL: %s\n", what); } }

static const char ID[] = "ac44247c261f2c6395b02153775a6172";
static const char TOKEN[] = "ABCDEFGHIJKLMNOPQRSTUVWXY4";

static void request() {
  uint8_t secret[32];
  for (int i = 0; i < 32; i++) secret[i] = static_cast<uint8_t>(i);
  const std::string body = std::string("{\"v\":2,\"id\":\"") + ID +
                           "\",\"secret\":\"000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f\","
                           "\"token\":\"" + TOKEN + "\"}";
  const std::string want = "POST /dongle/v1/enrol HTTP/1.1\r\nHost: cloud.example.invalid\r\n"
                           "Content-Type: application/json\r\nContent-Length: " +
                           std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
  char buf[CLOUD_ENROL_MAX];
  const size_t n = cloudEnrolRequest(buf, sizeof(buf), "cloud.example.invalid", ID, secret, TOKEN);
  expect(n == want.size() && !memcmp(buf, want.data(), n), "the request, byte for byte");
  const std::string longest(64, 'a');
  const size_t most = cloudEnrolRequest(buf, sizeof(buf), longest.c_str(), ID, secret, TOKEN);
  expect(most > 0 && most < CLOUD_ENROL_MAX, "the longest server name fits 512 bytes");
  expect(!cloudEnrolRequest(buf, n, "cloud.example.invalid", ID, secret, TOKEN), "a buffer too small gives nothing");
}

static std::string answer(const std::string &body, const char *status = "200 OK", bool length = true) {
  return std::string("HTTP/1.1 ") + status + "\r\nContent-Type: application/json\r\n" +
         (length ? "Content-Length: " + std::to_string(body.size()) + "\r\n" : std::string()) +
         "Connection: close\r\n\r\n" + body;
}

static bool parse(const std::string &resp, EnrolAnswer &a) { return cloudEnrolParse(resp.data(), resp.size(), a); }

static void answers() {
  EnrolAnswer a;
  expect(parse(answer("{\"state\":\"waiting\"}"), a) && a.state == ENROL_WAITING && !a.account[0], "waiting");
  expect(parse(answer("{\"state\":\"done\",\"account\":\"some.user-1\"}"), a) && a.state == ENROL_DONE &&
             !strcmp(a.account, "some.user-1"),
         "done");
  const struct { const char *reason; uint8_t code; } reasons[] = {
      {"used", ENROL_USED}, {"expired", ENROL_EXPIRED}, {"unknown", ENROL_UNKNOWN}, {"busy", ENROL_BUSY},
      {"something new", ENROL_UNKNOWN}};
  for (const auto &r : reasons)
    expect(parse(answer(std::string("{\"state\":\"refused\",\"reason\":\"") + r.reason + "\"}"), a) &&
               a.state == ENROL_REFUSED && a.reason == r.code,
           r.reason);
  expect(parse(answer("{\"state\":\"refused\"}"), a) && a.state == ENROL_REFUSED, "refused without a reason");
  expect(parse(answer("{\"state\":\"waiting\"}", "200 OK", false), a), "without a length");
  expect(!parse(answer("{\"state\":\"waiting\"}", "503 Service Unavailable"), a), "another status");
  expect(!parse(answer("{\"state\":\"refused\"}", "429 Too Many Requests"), a), "429 is asked again");
  const std::string full = answer("{\"state\":\"done\",\"account\":\"user\"}");
  expect(!parse(full.substr(0, full.size() - 3), a), "cut short");
  expect(!parse("HTTP/1.1 200 OK\r\nContent-Type: a", a), "headers only");
  expect(!parse(answer("nothing"), a), "not JSON");
  expect(!parse(answer("{\"state\":\"done\"}"), a), "done without an account");
  expect(!parse(answer("{\"state\":\"done\",\"account\":\"a b\"}"), a), "an account that is none");
  expect(!parse(answer("{\"state\":\"done\",\"account\":\"" + std::string(33, 'a') + "\"}"), a), "a long account");
  expect(!parse(answer("{\"state\":\"later\"}"), a), "an unknown state");
  // The longest answer the server sends: its own 64 character name, the date and the longest account name.
  const std::string body = "{\"state\":\"done\",\"account\":\"" + std::string(32, 'u') + "\"}";
  const std::string longest = "HTTP/1.1 200 OK\r\nServer: " + std::string(64, 'r') +
                              "\r\nDate: Thu, 30 Dec 2026 12:00:00 GMT\r\nContent-Type: application/json\r\n"
                              "Content-Length: " + std::to_string(body.size()) +
                              "\r\nConnection: close\r\nCache-Control: no-store\r\n\r\n" + body;
  expect(longest.size() <= CLOUD_ENROL_MAX && parse(longest, a) && a.state == ENROL_DONE, "the longest answer");
}

static void waits() {
  expect(cloudEnrolDelayMs(true, 0) == 15000 && cloudEnrolDelayMs(true, 9) == 15000, "15 s after an answer");
  expect(cloudEnrolDelayMs(false, 1) == 15000 && cloudEnrolDelayMs(false, 2) == 30000 &&
             cloudEnrolDelayMs(false, 3) == 60000 && cloudEnrolDelayMs(false, 4) == 120000 &&
             cloudEnrolDelayMs(false, 250) == 120000,
         "15, 30, 60, 120 s without one");
}

int main() {
  request();
  answers();
  waits();
  printf("cloud sign-up: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
