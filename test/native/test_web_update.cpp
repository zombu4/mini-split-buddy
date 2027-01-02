// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of who may upload, on the handlers of POST /update as src/web.cpp has them (cut out by run.sh), with
// upload.cpp is replaced by a recorder. Also the login and
// address checks every POST passes, the handlers of /reboot, /safemode and /factory behind them, and /api/cloud.
#include <Arduino.h>
#include <string>
#include <memory>
#include <vector>
#include "api_core.h"
#include "boot.h"
#include "cloud.h"
#include "config.h"
#include "safemode.h"
#include "upload.h"
#include "vault.h"

uint32_t fake_ms = 1000;
EspStub ESP;
BootMode gBootMode = BOOT_NORMAL;

enum { UPLOAD_FILE_START, UPLOAD_FILE_WRITE, UPLOAD_FILE_END, UPLOAD_FILE_ABORTED };
enum { HTTP_GET, HTTP_POST };
#define FACTORY_DONE_HTML "done"
#define FACTORY_FAILED_HTML "failed"
#define FACTORY_FORM_HTML ""
enum { BASIC_AUTH };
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
  int longUploads = 0;
  void msbLongUpload() { longUploads++; }
  int status = 0, verb = HTTP_POST;
  int method() { return verb; }
  hal::http::Upload &upload() { return up; }
  String header(const char *name) { return String((std::string(name) == "Origin" ? origin : host).c_str()); }
  bool authenticate(const char *u, const char *p) { return user == u && pass == p; }
  void requestAuthentication() { challenged = true; status = 401; }
  void requestAuthentication(int, std::nullptr_t, const String &) { requestAuthentication(); }
  std::vector<std::pair<std::string, std::string>> fields;  // the form and query fields of the request
  int args() { return static_cast<int>(fields.size()); }
  String argName(int i) { return String(fields[i].first.c_str()); }
  String arg(int i) { return String(fields[i].second.c_str()); }
  bool hasArg(const char *name) { return std::string(name) == "check" && check; }
  String arg(const char *) { return String(); }
  void send(int code, const char *, const String &text) { status = code; body = text.s; }
} server;

static std::string denied;
static int begun = 0, taken = 0, reboots = 0;
static bool checkOnlyBegun = false;
static const char *beginRefuses = nullptr;  // uploadBegin() refuses with this
void uploadNew() { denied = ""; }
void uploadDeny(const String &why) { denied = why.s; }
void uploadBegin(uint32_t, bool checkOnly) {
  begun++;
  checkOnlyBegun = checkOnly;
  if (beginRefuses) denied = beginRefuses;
}
void uploadData(uint8_t *, size_t) {}
void uploadEnd() {}
void uploadAbort() {}
static String errorText;
const String &uploadError() { errorText = String(denied.c_str()); return errorText; }
bool uploadTake() { if (denied.size()) return false; taken++; return true; }
static int discards = 0, discardsAtReset = -1;
void discardUpdate() { discards++; }
bool flashWriteActive() { return false; }
void scheduleReboot(uint32_t) { reboots++; }
bool onlineActive() { return false; }
static int factoryResets = 0, safeModes = 0, cloudStops = 0, stopsAtReset = -1;
bool factoryReset() { factoryResets++; discardsAtReset = discards; stopsAtReset = cloudStops; return true; }
void cloudStop() { cloudStops++; }  // the cloud link (cloud.h)
void safeModeForceNext() { safeModes++; }

// What the signed build's handlers call besides.
void uploadSource(const UploadSource &) {}
const char *uploadNote() { return nullptr; }
// The cloud link (cloud.h): what was asked of it, and what it answers.
static std::string asked, askedLine;
static int cloudAnswers = 200;
int cloudAction(const char *action, const char *line, std::string &error) {
  asked = action;
  askedLine = line;
  if (cloudAnswers != 200) error = "refused \"here\"";
  return cloudAnswers;
}
static bool cloudNoRoom = false;
String cloudDocument() { return String(cloudNoRoom ? "" : "{\"on\":false}"); }

static bool uploadBlocked = false;  // as web.cpp declares it
static bool restartPending = false;

#include "msb_update.inc"

static void post() {
  server.challenged = false;
  server.status = 0;
  server.longUploads = 0;
  begun = taken = reboots = 0;
  restartPending = false;  // the dongle has restarted since
  checkOnlyBegun = false;
  denied = "";
  server.up.status = UPLOAD_FILE_START;
  handleUpdateUpload();
  server.up.status = UPLOAD_FILE_END;
  handleUpdateUpload();
  handleUpdateDone();
  expect(server.longUploads == (beginRefuses ? 0 : begun), "the long limits for an accepted upload only");
}

// POST /reboot, /safemode and /factory: the answer's status, and what was done.
static int maintenance(void (*handler)()) {
  server.status = 0;
  server.body.clear();
  reboots = factoryResets = safeModes = cloudStops = 0;
  handler();
  return server.status;
}
static bool nothingDone() { return !reboots && !factoryResets && !safeModes; }

typedef std::vector<std::pair<std::string, std::string>> Fields;

// GET or POST /api/cloud with the fields given; the answer's status.
static int cloud(int verb, const Fields &fields) {
  server.verb = verb;
  server.fields = fields;
  server.status = 0;
  server.body.clear();
  asked.clear();
  askedLine.clear();
  handleCloud();
  server.verb = HTTP_POST;
  server.fields.clear();
  return server.status;
}

static void testCloud() {
  configDefaults(cfg);
  server.host = "192.0.2.5";
  server.origin = "";
  expect(cloud(HTTP_GET, {}) == 200 && server.body == "{\"on\":false}" && asked.empty(), "cloud: the document");
  for (const char *a : {"on", "off", "cancel", "forget"})
    expect(cloud(HTTP_POST, {{"action", a}, {"plain", "action=x"}}) == 200 && asked == a && askedLine.empty() &&
               server.body == "{\"on\":false}",
           std::string("cloud: ") + a);
  expect(cloud(HTTP_POST, {{"action", "link"}, {"line", "msb2;x"}}) == 200 && asked == "link" && askedLine == "msb2;x",
         "cloud: a link line");
  const std::vector<Fields> bad = {
      {}, {{"line", "x"}}, {{"action", "link"}}, {{"action", "line"}, {"line", "x"}}, {{"action", "on"}, {"line", "x"}},
      {{"action", "on"}, {"other", "1"}}, {{"action", "on"}, {"action", "off"}},
      {{"action", "link"}, {"line", "a"}, {"line", "b"}}};
  for (const Fields &f : bad)
    expect(cloud(HTTP_POST, f) == 400 && asked.empty() && server.body.find("\"error\"") != std::string::npos,
           "cloud: a refused field");
  for (int status : {400, 409}) {
    cloudAnswers = status;
    expect(cloud(HTTP_POST, {{"action", "on"}}) == status && server.body.find("refused \\\"here") != std::string::npos,
           "cloud: the link's refusal, escaped");
  }
  cloudAnswers = 200;
  cloudNoRoom = true;
  expect(cloud(HTTP_GET, {}) == 503 && server.body == "{\"error\":\"not enough free memory\"}", "cloud: no memory for the document");
  cloudNoRoom = false;
  server.origin = "http://elsewhere";
  expect(cloud(HTTP_POST, {{"action", "forget"}}) == 403 && asked.empty(), "cloud: another site's page");
  server.host = "attacker.example";
  server.origin = "http://attacker.example";
  expect(cloud(HTTP_POST, {{"action", "forget"}}) == 403 && asked.empty(), "cloud: a foreign Host");
  server.host = "192.0.2.5";
  server.origin = "";
  strcpy(cfg.web_user, "me");
  strcpy(cfg.web_pass, "secret");
  server.user = server.pass = "";
  expect(cloud(HTTP_GET, {}) == 401 && cloud(HTTP_POST, {{"action", "on"}}) == 401 && asked.empty(), "cloud: the login");
  server.user = "me";
  server.pass = "secret";
  expect(cloud(HTTP_POST, {{"action", "on"}}) == 200, "cloud: with it");
  cfg.web_user[0] = cfg.web_pass[0] = 0;
  server.user = server.pass = "";
}

int main() {
  configDefaults(cfg);
  server.origin = "";
  post();
  expect(begun == 1 && taken == 1 && server.status == 200 && reboots == 1, "an upload with no login is taken");
  beginRefuses = "the settings vault could not be brought up to date";
  post();
  expect(begun == 1 && server.longUploads == 0 && taken == 0, "refused by uploadBegin: the short limit stays");
  beginRefuses = nullptr;
  // The host rule of every request that changes something: without a login too.
  void (*const changes[])() = {handleReboot, handleSafeMode, handleFactory};
  server.host = "attacker.example";
  server.origin = "http://attacker.example";
  for (auto change : changes)
    expect(maintenance(change) == 403 && nothingDone() && server.body.find("name.local") != std::string::npos,
           "a foreign Host: no restart, no safe mode, no factory reset");
  server.verb = HTTP_GET;
  expect(authOk(), "a page is served under any name");
  server.verb = HTTP_POST;
  expect(!authOk() && server.status == 403, "the same name, POST: refused");
  for (const std::string &name : {std::string("192.0.2.5"), std::string(cfg.hostname),
                                  std::string(cfg.hostname) + ".local"}) {
    server.host = name;
    server.origin = "http://" + name;
    expect(maintenance(handleReboot) == 200 && reboots == 1, "restart by " + name);
    expect(maintenance(handleSafeMode) == 200 && safeModes == 1, "safe mode by " + name);
    expect(maintenance(handleFactory) == 200 && factoryResets == 1, "factory reset by " + name);
    expect(stopsAtReset == 1, "the cloud link stops before a factory reset");
  }
  server.host = "192.0.2.5";
  server.origin = "";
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
  expect(!checkOnlyBegun && reboots == 1, "ESP8266 has no check-only upload");
  // The stored login also guards an upload while the compiled defaults run.
  memset(fakeFlash.mem, 0xFF, sizeof(fakeFlash.mem));
  for (int i = 0; i < 4096; i++) fakeFlash.mem[i] = static_cast<uint8_t>(i * 7);  // sector 0 is never blank (vault.cpp)
  expect(configSave() && vaultState() == VAULT_OK, "settings stored, in the vault too");
  configDefaults(cfg);
  gBootMode = BOOT_SAFE_DEFAULTS;
  server.origin = "";
  server.check = false;
  server.pass = "wrong";
  post();
  expect(begun == 0 && server.status == 401 && reboots == 0, "safe defaults: an upload needs the stored login");
  server.pass = "secret";
  post();
  expect(begun == 1 && server.status == 200, "safe defaults: with it");
  gBootMode = BOOT_NORMAL;
  // A second POST in the time before the restart behind a good upload: nothing of the first one's is given up.
  post();
  expect(server.status == 200 && reboots == 1, "a good upload");
  begun = discards = reboots = 0;
  server.status = 0;
  handleUpdateDone();  // a POST without a file
  expect(server.status == 409 && discards == 0 && begun == 0 && reboots == 0 &&
             server.body.find("about to restart") != std::string::npos,
         "a second POST without a file: 409, the install stays");
  server.status = 0;
  server.up.status = UPLOAD_FILE_START;
  handleUpdateUpload();
  server.up.status = UPLOAD_FILE_END;
  handleUpdateUpload();
  handleUpdateDone();
  expect(server.status == 409 && discards == 0 && begun == 0 && reboots == 0, "a second POST with a file: the same");
  // A factory reset behind it gives the staged upload up before anything is erased.
  discards = 0;
  discardsAtReset = -1;
  expect(maintenance(handleFactory) == 200 && factoryResets == 1 && discardsAtReset == 1,
         "POST /factory behind a staged upload: discarded before the reset");
  // A failed upload leaves the next one accepted.
  beginRefuses = "refused";
  post();
  expect(server.status == 500, "a failed upload");
  beginRefuses = nullptr;
  begun = 0;
  server.up.status = UPLOAD_FILE_START;
  handleUpdateUpload();
  server.up.status = UPLOAD_FILE_END;
  handleUpdateUpload();
  handleUpdateDone();
  expect(begun == 1 && server.status == 200, "and the next one is taken");

  testCloud();

  printf("update gating (ESP8266): %d checks, %d failures\n", checks, fails);
  return fails ? 1 : 0;
}
