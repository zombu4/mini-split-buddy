// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of who may upload, on the handlers of POST /update as src/web.cpp has them (cut out by run.sh), with
// the ota_policy of the platform the test is built for. upload.cpp is replaced by a recorder.
#include <Arduino.h>
#include <string>
#include <memory>
#include "api_core.h"
#include "boot.h"
#include "config.h"
#ifdef MSB_ONLINE_UPDATE
#include "upload.h"
#endif
#include "hal/ota_policy.h"

uint32_t fake_ms = 1000;
EspStub ESP;
BootMode gBootMode = BOOT_NORMAL;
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
  std::string origin, host = "192.0.2.5", user, pass, body;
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

#ifdef MSB_ONLINE_UPDATE
// What the signed build's handlers call besides.
bool onlineActive() { return false; }
void uploadSource(const UploadSource &) {}
const char *uploadNote() { return nullptr; }
static bool uploadBlocked = false;  // as web.cpp declares it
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
  expect(begun == 1 && taken == 1 && server.status == 200 && reboots == 1, "an upload with no login is taken");
#ifdef MSB_ONLINE_UPDATE
  // A Host that does not name the dongle, with an Origin that matches it: refused with and without a login.
  server.host = "attacker.example";
  server.origin = "http://attacker.example";
  post();
  expect(begun == 0 && server.status == 403 && reboots == 0 && server.body.find("name.local") != std::string::npos,
         "a foreign Host: refused");
  strcpy(cfg.web_user, "me");
  strcpy(cfg.web_pass, "secret");
  server.user = "me";
  server.pass = "secret";
  post();
  expect(begun == 0 && server.status == 403 && reboots == 0, "a foreign Host, logged in: refused");
  cfg.web_user[0] = cfg.web_pass[0] = 0;
  server.user = server.pass = "";
  server.host = std::string(cfg.hostname) + ".local";
  server.origin = "http://" + server.host;
  post();
  expect(begun == 1 && server.status == 200 && reboots == 1, "by name.local");
  server.host = "192.0.2.5";
  server.origin = "";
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
  server.origin = "http://192.0.2.5";
  server.check = true;
  post();
#ifdef MSB_AMBZ2
  expect(checkOnlyBegun && server.status == 200 && reboots == 0 && server.body.find("nothing was written") != std::string::npos,
         "a check-only upload answers and does not restart");
#else
  expect(!checkOnlyBegun && reboots == 1, "ESP8266 has no check-only upload");
#endif
#if defined(MSB_ONLINE_UPDATE) && defined(MSB_AMBZ2)
  // The defaults of six crash resets keep the stored login here: it is asked for.
  memset(fakeLt.mem, 0xFF, sizeof(fakeLt.mem));
  expect(configSave(), "settings stored");
  hal::ota_policy::sixCrashDefaults(cfg);
  gBootMode = BOOT_SAFE_DEFAULTS;
  server.origin = "";
  server.check = false;
  server.pass = "wrong";
  post();
  expect(begun == 0 && server.status == 401 && reboots == 0, "safe defaults: wrong credentials");
  server.pass = "secret";
  post();
  expect(begun == 1 && server.status == 200, "safe defaults: the right ones");
  gBootMode = BOOT_NORMAL;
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
