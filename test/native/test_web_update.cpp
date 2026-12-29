// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of who may upload, on the handlers of POST /update as src/web.cpp has them (cut out by run.sh), with
// the ota_policy of the platform the test is built for. upload.cpp is replaced by a recorder.
#include <Arduino.h>
#include <string>
#include "api_core.h"
#include "config.h"
#include "hal/ota_policy.h"

uint32_t fake_ms = 1000;
EspStub ESP;
#ifdef MSB_AMBZ2
#include <libretiny.h>
FakeLt fakeLt;
#endif

enum { UPLOAD_FILE_START, UPLOAD_FILE_WRITE, UPLOAD_FILE_END, UPLOAD_FILE_ABORTED };
namespace hal::http {
struct Upload {
  int status = 0;
  uint8_t *buf = nullptr;
  size_t currentSize = 0;
};
inline uint32_t requestLength(const Upload &) { return 0; }
}
static inline void delay0() {}
#define delay(x) delay0()

static int fails = 0, checks = 0;
static void expect(bool ok, const std::string &what) {
  checks++;
  if (!ok) { fails++; printf("FAIL: %s\n", what.c_str()); }
}

struct Server {
  hal::http::Upload up;
  std::string origin, host = "dongle", user, pass, body;
  bool check = false, challenged = false;
  int status = 0;
  hal::http::Upload &upload() { return up; }
  String header(const char *name) { return String((std::string(name) == "Origin" ? origin : host).c_str()); }
  bool authenticate(const char *u, const char *p) { return user == u && pass == p; }
  void requestAuthentication() { challenged = true; status = 401; }
  bool hasArg(const char *name) { return std::string(name) == "check" && check; }
  String arg(const char *) { return String(); }
  void send(int code, const char *, const String &text) { status = code; body = text.s; }
} server;

static std::string denied;
static int begun = 0, taken = 0, reboots = 0;
static bool checkOnlyBegun = false;
void uploadNew() { denied = ""; }
void uploadDeny(const String &why) { denied = why.s; }
void uploadBegin(uint32_t, bool checkOnly) { begun++; checkOnlyBegun = checkOnly; }
void uploadData(uint8_t *, size_t) {}
void uploadEnd() {}
void uploadAbort() {}
static String errorText;
const String &uploadError() { errorText = String(denied.c_str()); return errorText; }
bool uploadTake() { if (denied.size()) return false; taken++; return true; }
void discardUpdate() {}
bool flashWriteActive() { return false; }
void scheduleReboot(uint32_t) { reboots++; }
#ifdef MSB_AMBZ2
namespace ambz2guard {
bool uploadWasCheckOnly() { return checkOnlyBegun; }
bool locked() { return false; }
}
#endif

#include "msb_update.inc"

static void post() {
  server.challenged = false;
  server.status = 0;
  begun = taken = reboots = 0;
  checkOnlyBegun = false;
  denied = "";
  server.up.status = UPLOAD_FILE_START;
  handleUpdateUpload();
  server.up.status = UPLOAD_FILE_END;
  handleUpdateUpload();
  handleUpdateDone();
}

int main() {
  configDefaults(cfg);
  server.origin = "";
  post();
#ifdef MSB_AMBZ2
  expect(begun == 0 && server.status == 500 && server.body.find("set a web login first") != std::string::npos &&
             reboots == 0,
         "no web login: refused");
#else
  expect(begun == 1 && taken == 1 && server.status == 200 && reboots == 1, "ESP8266: an upload with no login is taken");
#endif
  strcpy(cfg.web_user, "me");
  strcpy(cfg.web_pass, "secret");
  post();
  expect(begun == 0 && server.challenged, "wrong credentials: refused and asked");
  server.user = "me";
  server.pass = "secret";
  post();
  expect(begun == 1 && taken == 1 && server.status == 200 && reboots == 1, "the right ones: taken, restart");
  server.origin = "http://elsewhere";
  post();
  expect(begun == 0 && server.status == 403 && reboots == 0, "another site's page: refused");
  server.origin = "http://dongle";
  server.check = true;
  post();
#ifdef MSB_AMBZ2
  expect(checkOnlyBegun && server.status == 200 && reboots == 0 && server.body.find("nothing was written") != std::string::npos,
         "a check-only upload answers and does not restart");
#else
  expect(!checkOnlyBegun && reboots == 1, "ESP8266 has no check-only upload");
#endif
#ifndef MSB_AMBZ2
  Config c = cfg;
  strcpy(c.wifi_ssid, "home");
  hal::ota_policy::sixCrashDefaults(c);
  expect(!c.web_user[0] && strcmp(c.wifi_ssid, "home"), "ESP8266: the compiled defaults after six crashes");
  expect(!hal::ota_policy::settingsLocked() && !hal::ota_policy::settingsRefusal(), "ESP8266: never locked");
#endif
  printf("update gating (%s): %d checks, %d failures\n",
#ifdef MSB_AMBZ2
         "RTL8720CF",
#else
         "ESP8266",
#endif
         checks, fails);
  return fails ? 1 : 0;
}
