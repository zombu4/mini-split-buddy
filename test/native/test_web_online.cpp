// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of what the signed builds add to src/web.cpp (cut out by run.sh): an upload while a download is
// installed, and the three requests of the online update.
#include <Arduino.h>
#include <memory>
#include <string>
#include "api_core.h"
#include "boot.h"
#include "config.h"
#include "online.h"
#include "upload.h"
#include "vault.h"

uint32_t fake_ms = 1000;
EspStub ESP;
BootMode gBootMode = BOOT_NORMAL;

enum { UPLOAD_FILE_START, UPLOAD_FILE_WRITE, UPLOAD_FILE_END, UPLOAD_FILE_ABORTED };
namespace hal::http {
struct Upload {
  int status = 0;
  uint8_t *buf = nullptr;
  size_t currentSize = 0;
};
inline uint32_t requestLength(const Upload &) { return 0; }
}
#define delay(x) ((void)0)

static int fails = 0, checks = 0;
static void expect(bool ok, const std::string &what) {
  checks++;
  if (!ok) { fails++; printf("FAIL: %s\n", what.c_str()); }
}

struct Server {
  hal::http::Upload up;
  std::string origin, host = "192.0.2.5", user = "me", pass = "secret", body;
  std::string testbuild, version, daily, prerelease;
  int status = 0;
  int longUploads = 0;
  void msbLongUpload() { longUploads++; }
  hal::http::Upload &upload() { return up; }
  String header(const char *name) { return String((std::string(name) == "Origin" ? origin : host).c_str()); }
  bool authenticate(const char *u, const char *p) { return user == u && pass == p; }
  void requestAuthentication() { status = 401; }
  const std::string &of(const char *name) const {
    return std::string(name) == "testbuild" ? testbuild
           : std::string(name) == "version" ? version
           : std::string(name) == "daily"   ? daily
                                            : prerelease;
  }
  bool hasArg(const char *name) { return !of(name).empty(); }
  String arg(const char *name) { return String(of(name).c_str()); }
  void send(int code, const char *, const String &text) { status = code; body = text.s; }
} server;

static bool active = false, authorized = true, noteOn = false;
static int calls = 0, uploadCalls = 0, reboots = 0, gotDaily = -2, gotPre = -2;
static std::string installed;
static bool fromTestbuild = false;
bool onlineActive() { return active; }
int onlineCheck(const char *&why) { calls++; why = "checked less than a minute ago"; return 429; }
int onlineInstall(const char *version, const char *&) { calls++; installed = version; return 200; }
int onlineOptions(int daily, int pre, const char *&) { calls++; gotDaily = daily; gotPre = pre; return 200; }
static bool settingsAuthOk() { return authorized; }

void uploadNew() { uploadCalls++; }
void uploadDeny(const String &) { uploadCalls++; }
void uploadBegin(uint32_t, bool) { uploadCalls++; }
void uploadData(uint8_t *, size_t) { uploadCalls++; }
void uploadEnd() { uploadCalls++; }
void uploadAbort() { uploadCalls++; }
void uploadSource(const UploadSource &s) { uploadCalls++; fromTestbuild = s.testbuild; }
const char *uploadNote() { return noteOn ? "a pre-release was installed" : nullptr; }
static String errorText;
const String &uploadError() { return errorText; }
bool uploadTake() { uploadCalls++; return true; }
static int discards = 0;
void discardUpdate() { discards++; }
bool flashWriteActive() { return false; }
void scheduleReboot(uint32_t) { reboots++; }

static bool uploadBlocked = false;  // as web.cpp declares it
static bool restartPending = false;
#include "msb_bool.inc"
#include "msb_update.inc"
#include "msb_online.inc"

static void post() {
  uploadCalls = reboots = 0;
  restartPending = false;  // the dongle has restarted since
  server.longUploads = 0;
  server.up.status = UPLOAD_FILE_START;
  handleUpdateUpload();
  server.up.status = UPLOAD_FILE_WRITE;
  handleUpdateUpload();
  server.up.status = UPLOAD_FILE_END;
  handleUpdateUpload();
  handleUpdateDone();
}

int main() {
  configDefaults(cfg);
  post();
  expect(server.status == 200 && reboots == 1 && !fromTestbuild, "an upload");
  expect(server.longUploads == 1, "an accepted upload gets the long limits");
  server.testbuild = "1";
  noteOn = true;
  post();
  expect(fromTestbuild && server.body.find("a pre-release was installed") != std::string::npos && reboots == 1,
         "?testbuild=1 and the note");
  noteOn = false;
  strcpy(cfg.web_user, "me");
  strcpy(cfg.web_pass, "secret");
  server.pass = "wrong";
  fromTestbuild = false;
  post();
  expect(!fromTestbuild && server.status == 401, "?testbuild=1 is not passed on before the login");
  expect(server.longUploads == 0, "a refused upload keeps the short limits");
  server.pass = "secret";
  cfg.web_user[0] = cfg.web_pass[0] = 0;
  server.testbuild = "yes";
  post();
  expect(!fromTestbuild, "only ?testbuild=1 asks for a test build");
  server.testbuild = "";

  // A download is installed: upload.cpp is not touched by another request.
  active = true;
  post();
  expect(server.status == 409 && uploadCalls == 0 && reboots == 0, "upload during a download");
  expect(server.longUploads == 0, "nor the long limits");
  uploadCalls = 0;
  server.up.status = UPLOAD_FILE_START;
  handleUpdateUpload();
  active = false;  // the download fails while the request is still being read
  server.up.status = UPLOAD_FILE_ABORTED;
  handleUpdateUpload();
  handleUpdateDone();
  expect(server.status == 409 && uploadCalls == 0, "a request that began during a download stays refused");
  post();
  expect(server.status == 200, "the next one is taken");

  // Without a web login a release is installed.
  server.version = "2.4.1";
  handleOnlineInstall();
  expect(server.status == 200 && calls == 1 && installed == "2.4.1", "install without a login");

  // A Host that does not name the dongle, with an Origin that matches it: refused with and without a login.
  server.host = "attacker.example";
  server.origin = "http://attacker.example";
  for (const char *user : {"", "me"}) {
    strcpy(cfg.web_user, user);
    strcpy(cfg.web_pass, *user ? "secret" : "");
    void (*const requests[])() = {handleOnlineCheck, handleOnlineInstall, handleOnlineOptions};
    for (auto request : requests) {
      calls = 0;
      server.status = 0;
      request();
      expect(server.status == 403 && calls == 0 && server.body.find("name.local") != std::string::npos,
             std::string("a foreign Host, user ") + user);
    }
    post();
    expect(server.status == 403 && reboots == 0, std::string("a foreign Host on an upload, user ") + user);
  }
  cfg.web_user[0] = cfg.web_pass[0] = 0;
  server.host = std::string(cfg.hostname) + ".local";
  server.origin = "http://" + server.host;
  post();
  expect(server.status == 200 && reboots == 1, "an upload by name.local");
  server.host = "192.0.2.5";
  server.origin = "";

  // Six crashes: the compiled defaults have no login, the stored record's is asked for.
  memset(fakeFlash.mem, 0xFF, sizeof(fakeFlash.mem));
  for (int i = 0; i < 4096; i++) fakeFlash.mem[i] = static_cast<uint8_t>(i * 7);  // sector 0 is never blank (vault.cpp)
  strcpy(cfg.web_user, "me");
  strcpy(cfg.web_pass, "secret");
  expect(configSave() && vaultState() == VAULT_OK, "a stored login, in the vault too");
  configDefaults(cfg);
  gBootMode = BOOT_SAFE_DEFAULTS;
  server.pass = "wrong";
  post();
  expect(server.status == 401 && reboots == 0, "safe defaults: an upload needs the stored login");
  server.pass = "secret";
  post();
  expect(server.status == 200 && reboots == 1, "safe defaults: with it");
  gBootMode = BOOT_NORMAL;
  server.pass = "wrong";
  post();
  expect(server.status == 200 && reboots == 1, "normal mode: the login of cfg, none here");
  server.pass = "secret";

  authorized = false;
  calls = 0;
  handleOnlineCheck();
  handleOnlineInstall();
  handleOnlineOptions();
  expect(calls == 0, "not authorized: nothing");
  authorized = true;
  handleOnlineCheck();
  expect(server.status == 429 && server.body.find("less than a minute") != std::string::npos, "the reason");
  server.daily = "1";
  handleOnlineOptions();
  expect(server.status == 200 && gotDaily == 1 && gotPre == -1, "one switch");
  server.daily = "";
  server.prerelease = "0";
  handleOnlineOptions();
  expect(gotDaily == -1 && gotPre == 0, "the other");
  server.prerelease = "maybe";
  calls = 0;
  handleOnlineOptions();
  expect(server.status == 400 && calls == 0, "not 0 or 1");

  // A second POST behind a good upload, while its restart is pending: upload.cpp is not called.
  post();
  expect(server.status == 200 && reboots == 1, "a good upload");
  uploadCalls = discards = reboots = 0;
  handleUpdateDone();
  expect(server.status == 409 && uploadCalls == 0 && discards == 0 && reboots == 0, "a second POST without a file");
  server.up.status = UPLOAD_FILE_START;
  handleUpdateUpload();
  server.up.status = UPLOAD_FILE_WRITE;
  handleUpdateUpload();
  server.up.status = UPLOAD_FILE_END;
  handleUpdateUpload();
  handleUpdateDone();
  expect(server.status == 409 && uploadCalls == 0 && discards == 0 && server.longUploads == 1 && reboots == 0,
         "a second POST with a file");

  printf("update page requests of the signed builds: %d checks, %d failures\n", checks, fails);
  return fails ? 1 : 0;
}
