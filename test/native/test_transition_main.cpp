// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of transition/main.cpp itself: its setup(), its request handlers and its ArduinoOTA hooks, with
// upload.cpp, vault.cpp and the policy behind them. Use: test_transition_main <1 MB raw> <1 MB gzip> <4 MB gzip>
#include <ArduinoOTA.h>
#include <ESP8266WebServer.h>
#include <Updater.h>
#include "diag.h"
#include "netmgr.h"
#include "safemode.h"
#include "vault_test.h"

void setup();

uint32_t fake_ms = 1000;
EspStub ESP;

static BootMode bootMode = BOOT_NORMAL;
BootMode safeModeBegin() { return bootMode; }
void safeModeLoop() {}
void diagBegin() {}
void diagLoop() {}
void diagSetPhase(DiagPhase) {}
void diagPause(bool) {}
void diagRecordCause(DiagCause) {}
void netBegin() {}
void netLoop() {}

static ESP8266WebServer &web() { return *ESP8266WebServer::last; }

static bool staged() {
  eboot_command cmd;
  return eboot_command_read(&cmd) == 0;
}

static std::string request(const char *path, HTTPMethod method, const char *key = nullptr, const char *value = "") {
  web().requestMethod = method;
  web().args.clear();
  if (key) web().args[key] = value;
  web().status = 0;
  web().body.clear();
  web().routes.at({path, method}).handler();
  return web().body;
}

static bool has(const std::string &text, const char *part) { return text.find(part) != std::string::npos; }

// A browser's upload of one file: the upload handler's calls, then the handler that answers.
static int upload(const Bytes &file) {
  eboot_command_clear();
  Update = UpdaterClass();
  web().requestMethod = HTTP_POST;
  auto &route = web().routes.at({"/update", HTTP_POST});
  HTTPUpload &u = web().up;
  u.status = UPLOAD_FILE_START;
  u.contentLength = file.size() + 200;
  route.upload();
  u.status = UPLOAD_FILE_WRITE;
  for (size_t i = 0; i < file.size(); i += sizeof(u.buf)) {
    u.currentSize = file.size() - i < sizeof(u.buf) ? file.size() - i : sizeof(u.buf);
    memcpy(u.buf, &file[i], u.currentSize);
    route.upload();
  }
  u.status = UPLOAD_FILE_END;
  route.upload();
  web().status = 0;
  route.handler();
  return web().status;
}

static bool ota(Bytes file, int command = U_FLASH) {
  eboot_command_clear();
  Update = UpdaterClass();
  Update.begin(file.size(), U_FLASH);
  ArduinoOTA.command = command;
  ArduinoOTA.start();
  if (!Update.isRunning()) return false;
  Update.write(file.data(), file.size());
  ArduinoOTA.progress(file.size(), file.size());
  return Update.end() && staged();
}

static void freshChip() {
  blank();
  flashchip->chip_size = fakeFlash.headerSize = 0x100000;
  fillSdk();
}

static Config home(const char *ssid) {
  Config c = settings(ssid);
  strcpy(c.web_user, "admin");
  c.crc = configCrc(c);
  return c;
}

int main(int argc, char **argv) {
  if (argc != 4) return 2;
  const Bytes raw = load(argv[1]), gz = load(argv[2]), gz4 = load(argv[3]);
  Bytes raw4 = raw;
  raw4[3] = 0x40;

  freshChip();
  put(OLD_A, home("home<1>"), 1);
  const Bytes a = sector(OLD_A);
  setup();
  expect(has(request("/status", HTTP_GET), "\"vault\":\"verified\",\"settings\":\"stored\""), "verified at boot");

  // The refusal the unit check makes before the move, and what is taken.
  expect(upload(raw4) == 500 && has(web().body, "Not installed") && !staged(), "raw 4 MB image refused");
  expect(upload(raw) == 500 && !staged(), "raw image without the project's name");
  expect(upload(gz) == 200 && staged(), "1 MB gzip file taken");
  expect(upload(gz4) == 200 && staged(), "4 MB gzip file taken with a verified vault");
  web().loginOk = false;
  expect(upload(gz4) == 401 && !staged(), "no login, no upload");
  web().loginOk = true;
  web().headers["Origin"] = "http://elsewhere";
  web().headers["Host"] = "dongle";
  expect(upload(gz4) == 403 && !staged(), "another site's page");
  web().headers.clear();
  fakeFlash.eraseFails = true;
  *at(SDK_1M) ^= 1;  // the copies are behind and cannot be written
  expect(upload(gz4) == 500 && !staged(), "refreshed before the upload: not verified, refused");
  fakeFlash.eraseFails = false;
  expect(upload(gz4) == 200, "and taken once the copies can be written");

  expect(ota(gz) && ota(gz4), "ArduinoOTA: both gzip files");
  expect(!ota(raw4) && !staged(), "ArduinoOTA: raw 4 MB image");
  expect(!ota(raw) && !staged(), "ArduinoOTA: raw image without the project's name");
  expect(!ota(gz, U_FS) && !staged(), "ArduinoOTA: filesystem image");
  expect(sector(OLD_A) == a && untouched(0xFA000, 0x100000), "the settings and SDK sectors are not written");

  // Both sides saved: the page asks, the 4 MB file waits.
  fourSaved(home("from4m"));
  expect(upload(gz4) == 200, "4 MB settings newer, 1 MB unchanged: no question");
  expect(has(request("/", HTTP_GET), "starts with the vault's settings") && has(web().body, "from4m") &&
             has(web().body, "home&lt;1&gt;"), "the page names both");
  Config changed = home("home<1>");
  changed.clean_sent_day = 20000;
  changed.crc = configCrc(changed);
  put(OLD_B, changed, 2);
  expect(upload(gz4) == 500 && !staged() && !ota(gz4), "4 MB file refused until chosen");
  expect(has(request("/status", HTTP_GET), "\"vault\":\"choose\"") && has(web().body, "\"vault_differs\":true"),
         "status says choose");
  expect(has(request("/", HTTP_GET), "action=\"/choose\""), "the page offers the choice");
  expect(upload(gz) == 200, "the way back stays open");
  std::string backup = request("/backup", HTTP_GET, "side", "4m");
  expect(backup.size() == sizeof(Config) && has(backup, "from4m"), "the vault's settings can be downloaded");
  backup = request("/backup", HTTP_GET);
  expect(backup.size() == sizeof(Config) && has(backup, "home<1>"), "and the ones in use");
  request("/choose", HTTP_POST, "side", "both");
  expect(web().status == 409 && vaultState() == VAULT_CHOOSE, "no such side");
  request("/choose", HTTP_POST, "side", "4m");
  expect(web().status == 303 && web().location == "/" && vaultState() == VAULT_OK && vaultHas("from4m"), "chosen");
  request("/choose", HTTP_POST, "side", "1m");
  expect(web().status == 409 && vaultHas("from4m"), "nothing left to choose");
  expect(upload(gz4) == 200 && staged() && vaultHas("from4m"), "and the 4 MB file is taken");

  // No web login: both sides can still be downloaded, with every password blank.
  freshChip();
  setup();
  expect(!has(request("/", HTTP_GET), "href=\"/backup"), "no settings: no download offered");
  request("/backup", HTTP_GET);
  expect(web().status == 404, "and none given");
  auto secrets = [](const char *ssid, const char *user) {
    Config c = settings(ssid);
    strcpy(c.web_user, user);
    strcpy(c.wifi_pass, "pw-wifi");
    strcpy(c.ap_pass, "pw-ap-12");
    strcpy(c.web_pass, "pw-web");
    strcpy(c.ota_pass, "pw-ota");
    strcpy(c.mqtt_pass, "pw-mqtt");
    c.crc = configCrc(c);
    return c;
  };
  auto blanked = [](const std::string &file, const char *ssid) {
    Config c;
    if (file.size() != sizeof(c)) return false;
    memcpy(&c, file.data(), sizeof(c));
    return !has(file, "pw-") && !c.wifi_pass[0] && !c.ap_pass[0] && !c.web_pass[0] && !c.ota_pass[0] &&
           !c.mqtt_pass[0] && !strcmp(c.wifi_ssid, ssid) && c.crc == configCrc(c);
  };
  put(OLD_A, secrets("open1m", ""), 1);
  setup();
  fourSaved(secrets("open4m", ""));
  put(OLD_B, secrets("later1m", ""), 2);
  setup();
  expect(has(request("/", HTTP_GET), "action=\"/choose\""), "choose without a web login");
  expect(has(web().body, "href=\"/backup?side=4m\"") && has(web().body, "href=\"/backup\"") &&
             has(web().body, "without the passwords"),
         "both downloads offered, and what they lack");
  expect(blanked(request("/backup", HTTP_GET, "side", "4m"), "open4m") && web().status == 200, "the vault's side");
  expect(blanked(request("/backup", HTTP_GET), "later1m") && web().status == 200, "the side in use");
  expect(vaultState() == VAULT_CHOOSE && vaultHas("open4m"), "a download changes nothing");

  // With a web login the files keep the passwords.
  freshChip();
  put(OLD_A, secrets("locked", "admin"), 1);
  setup();
  expect(has(request("/", HTTP_GET), "the file holds the passwords"), "page says so");
  expect(has(request("/backup", HTTP_GET), "pw-wifi") && has(web().body, "pw-mqtt"), "full record behind a login");
  web().loginOk = false;
  request("/backup", HTTP_GET);
  expect(web().status == 401 && !has(web().body, "pw-"), "not without the login");
  web().loginOk = true;

  // Safe mode on the defaults: a stored login still guards the download, wherever it is stored.
  struct Guard { const char *what, *stored1m, *vault; };
  for (const Guard &g : {Guard{"stored and vault", "admin", "admin"}, Guard{"stored record only", "admin", ""},
                         Guard{"vault record only", "", "admin"}, Guard{"vault alone", nullptr, "admin"}}) {
    bootMode = BOOT_NORMAL;
    freshChip();
    put(OLD_A, secrets("kept1m", g.vault), 1);
    setup();
    if (g.stored1m) put(OLD_A, secrets("kept1m", g.stored1m), 2);
    else memset(at(OLD_A), 0xFF, 4096);
    bootMode = BOOT_SAFE_DEFAULTS;
    setup();
    web().loginOk = false;
    web().askedUser.clear();
    request("/backup", HTTP_GET);
    expect(web().status == 401 && !has(web().body, "kept1m") && web().askedUser == "admin" &&
               web().askedPass == "pw-web", g.what);
    request("/backup", HTTP_GET, "side", "4m");
    expect(web().status == 401 && !has(web().body, "kept1m"), g.what);
    web().loginOk = true;
    expect(has(request("/", HTTP_GET), "the file holds the passwords") && !has(web().body, "no web login is set"),
           g.what);
    expect(has(request("/backup", HTTP_GET), "pw-wifi") && web().status == 200, g.what);
  }
  bootMode = BOOT_NORMAL;
  freshChip();
  put(OLD_A, secrets("noguard", ""), 1);
  setup();
  bootMode = BOOT_SAFE_DEFAULTS;
  setup();
  web().loginOk = false;
  expect(has(request("/", HTTP_GET), "no web login is set"), "safe defaults, no login stored: the page says so");
  expect(blanked(request("/backup", HTTP_GET), "noguard") && web().status == 200, "and the download is blank");
  web().loginOk = true;
  bootMode = BOOT_NORMAL;

  // Safe mode: looks, writes nothing, takes the 1 MB build only.
  freshChip();
  put(OLD_A, home("home"), 1);
  setup();
  bootMode = BOOT_SAFE;
  const int writes = fakeFlash.writes, erases = fakeFlash.erases;
  setup();
  expect(has(request("/status", HTTP_GET), "\"vault\":\"unchecked\""), "safe mode names the vault");
  expect(has(request("/", HTTP_GET), "unchecked"), "on the page too");
  expect(fakeFlash.writes == writes && fakeFlash.erases == erases, "safe mode writes nothing");
  expect(upload(gz4) == 500 && !staged(), "safe mode: no layout change");
  expect(upload(gz) == 200, "safe mode: the way back");

  printf("transition handlers: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
