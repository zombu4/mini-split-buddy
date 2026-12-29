// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// transition/main.cpp - the transition firmware (env transition, 1 MB layout): what a 4 MB dongle runs between the
// regular firmware and the 4 MB build. It joins the network with the stored settings (or opens the hotspot), copies
// the settings and the SDK's sectors above 1 MB (vault.h), and takes the next firmware (policy.h). It does not drive
// the indoor unit, has no MQTT, and never writes the settings sectors or 0xFC000-0xFFFFF: its settings writes are
// held from the start.
#include <Arduino.h>
#include <ArduinoOTA.h>
#include <ESP8266WebServer.h>
#include <ESP8266WiFi.h>
#include <Updater.h>
#include <memory>
#include "../api_core.h"
#include "../config.h"
#include "../diag.h"
#include "../imagecheck.h"
#include "../netmgr.h"
#include "../safemode.h"
#include "../upload.h"
#include "../vault.h"
#include "../version.h"
#include "../web.h"
#include "policy.h"

#ifndef BUILD_ID
#define BUILD_ID __DATE__ " " __TIME__
#endif

BootMode gBootMode = BOOT_NORMAL;

static ESP8266WebServer server(80);
static uint32_t rebootAt = 0;
static bool flashing = false;
static const char *source = "none";  // where the settings in use came from

void scheduleReboot(uint32_t delayMs) {
  uint32_t t = millis() + delayMs;
  if (t == 0) t = 1;
  rebootAt = t;
}

bool flashWriteActive() { return flashing; }

// Brings the vault and the radio copies up to date and loads the settings to run with. A safe mode writes nothing and
// only looks at what the vault holds.
static void loadSettings(Config &into) {
  std::unique_ptr<Config> c(new Config);
  const bool stored = configReadStored(*c);
  if (gBootMode != BOOT_NORMAL) vaultInspect();
  if (gBootMode == BOOT_NORMAL && vaultRefresh(*c)) {
    memcpy(&into, c.get(), sizeof(Config));
    source = stored ? "stored" : "vault";
  } else if (stored && gBootMode != BOOT_SAFE_DEFAULTS) {
    memcpy(&into, c.get(), sizeof(Config));
    source = "stored";
  } else {
    configDefaults(into);
    source = "none";
  }
}

// Right before an upload: the vault and the radio copies as they are now.
static void refreshVault() {
  if (gBootMode != BOOT_NORMAL) return;
  std::unique_ptr<Config> c(new Config);
  vaultRefresh(*c);
}

void prepareForFlashWrite() {
  flashing = true;
  diagPause(true);  // an upload may hold loop() in one handler for a long time
}

// ---------------------------------------------------------------- web
static bool originAllowed() {
  return apiOriginAllowed(server.header("Origin").c_str(), server.header("Host").c_str());
}

static bool loggedIn() { return !cfg.web_user[0] || server.authenticate(cfg.web_user, cfg.web_pass); }

static bool authOk() {
  if (server.method() == HTTP_POST && !originAllowed()) {
    server.send(403, F("text/plain"), F("cross-origin request refused"));
    return false;
  }
  if (loggedIn()) return true;
  server.requestAuthentication();
  return false;
}

static const char PAGE_HEAD[] PROGMEM =
    "<!DOCTYPE html><meta charset=\"utf-8\"><meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>Mini Split Buddy transition</title>"
    "<body style=\"font-family:sans-serif;max-width:34em;margin:1em auto;padding:0 1em\">"
    "<h1>Transition firmware</h1>"
    "<p>This firmware only moves a 4 MB dongle to the 4 MB layout. It does not control the indoor unit and it does "
    "not use MQTT; the unit keeps running on its own.</p>";

static const char PAGE_TAIL[] PROGMEM =
    "<ol><li>The settings vault above must read <b>verified</b>. With <b>none</b>, go back and save the settings once "
    "in the 1 MB firmware. With <b>choose</b>, choose above. With <b>unchecked</b> (safe mode), restart.</li>"
    "<li>Upload <b>firmware.bin.gz of the 4 MB build</b>. Keep the power on until the dongle is back.</li></ol>"
    "<p>To go back, upload the 1 MB firmware.bin.gz. It is always taken.</p>"
    "<form method=\"post\" action=\"/update\" enctype=\"multipart/form-data\">"
    "<input type=\"file\" name=\"firmware\" required> <button>Upload</button></form>"
    "<form method=\"post\" action=\"/reboot\"><button>Restart and check again</button></form>"
    "<p><small>" FW_COPYRIGHT " This firmware uses the ESP8266 Arduino core, covered by the GNU Lesser General "
    "Public License 2.1; license texts: THIRD-PARTY.md and licenses/LGPL-2.1.txt in the source repository and "
    "attached to each release.</small></p>";

static String row(const char *name, const String &value) {
  return String("<p>") + name + ": <b>" + value + "</b></p>";
}

// Text of a stored setting as page text.
static String escaped(const char *text) {
  String s;
  for (; *text; text++) {
    if (*text == '&') s += "&amp;";
    else if (*text == '<') s += "&lt;";
    else if (*text == '>') s += "&gt;";
    else if (*text == '"') s += "&quot;";
    else s += *text;
  }
  return s;
}

static String named(const Config &c) {
  return String("Wi-Fi <b>") + escaped(c.wifi_ssid) + "</b>, device name <b>" + escaped(c.hostname) + "</b>";
}

// A record to download: the vault's, or the stored one and, with none stored, the vault's. False if there is none.
static bool backupRecord(Config &c, bool vault) {
  return (!vault && configReadStored(c)) || vaultReadRecord(c);
}

// The web login over the stored settings, into c: the one in use, else the one the stored record or the vault's holds.
// Safe mode can run on the defaults, which have none, over records that do. False: no login is stored.
static bool storedLogin(Config &c) {
  if (cfg.web_user[0]) {
    memcpy(&c, &cfg, sizeof(Config));
    return true;
  }
  return (configReadStored(c) && c.web_user[0]) || (vaultReadRecord(c) && c.web_user[0]);
}

// A link to such a download. It says what the file holds: the passwords only go out behind a web login.
static String download(const char *href, const char *what) {
  std::unique_ptr<Config> login(new Config);
  return String("<a href=\"") + href + "\">" + what + "</a> (" +
         (storedLogin(*login) ? "the file holds the passwords" : "without the passwords: no web login is set") + ")";
}

// What the 4 MB build starts with where that is not what this firmware runs with, and the choice between the two.
static String sides() {
  std::unique_ptr<Config> held(new Config);
  if (!vaultDiffers() || !vaultReadRecord(*held)) return String();
  String s = String("<p>In use now (1 MB firmware): ") + named(cfg) + ".<br>In the vault (saved by the 4 MB build): " +
             named(*held) + ". " + download("/backup?side=4m", "Download these") + ".</p>";
  if (vaultState() != VAULT_CHOOSE) return s + "<p>The 4 MB build starts with the vault's settings.</p>";
  return s + "<p>Both were saved since they last matched. Choose what the 4 MB build starts with:</p>"
             "<form method=\"post\" action=\"/choose\">"
             "<button name=\"side\" value=\"1m\">The settings in use now</button> "
             "<button name=\"side\" value=\"4m\">The vault's settings</button></form>";
}

static void handleChoose() {
  if (!authOk()) return;
  const bool four = server.arg(F("side")) == "4m";
  if (gBootMode != BOOT_NORMAL || vaultState() != VAULT_CHOOSE || (!four && server.arg(F("side")) != "1m")) {
    server.send(409, F("text/plain"), F("there is nothing to choose"));
    return;
  }
  std::unique_ptr<Config> c(new Config);
  vaultRefresh(*c, four ? CHOOSE_4M : CHOOSE_1M);
  server.sendHeader(F("Location"), F("/"));
  server.send(303, F("text/plain"), String("vault: ") + vaultStateName());
}

static void handlePage() {
  if (!authOk()) return;
  String s = FPSTR(PAGE_HEAD);
  s += row("Settings vault", vaultStateName());
  s += row("Settings in use", source);
  s += row("Flash chip", String(ESP.getFlashChipRealSize() / 1024) + " KB");
  s += row("Room for an upload", String(updateRoom()) + " bytes");
  s += row("Build", String(FW_VERSION " " BUILD_ID));
  s += sides();
  std::unique_ptr<Config> c(new Config);
  if (backupRecord(*c, false)) s += "<p>" + download("/backup", "Download the settings") + ".</p>";
  s += FPSTR(PAGE_TAIL);
  server.send(200, F("text/html; charset=utf-8"), s);
}

static void handleStatus() {
  if (!authOk()) return;
  String s = F("{\"firmware\":\"transition\",\"version\":\"" FW_VERSION "\",\"build_id\":\"");
  s += String(BUILD_ID) + "\",\"flash_layout\":\"1m\",\"flash_size\":" + String(ESP.getFlashChipRealSize());
  s += String(",\"vault\":\"") + vaultStateName() + "\",\"settings\":\"" + source + "\"";
  s += String(",\"vault_differs\":") + (vaultDiffers() ? "true" : "false");
  s += String(",\"update_free\":") + String(updateRoom()) + "}";
  server.send(200, F("application/json"), s);
}

static void withoutPasswords(Config &c) {
  memset(c.wifi_pass, 0, sizeof(c.wifi_pass));
  memset(c.ap_pass, 0, sizeof(c.ap_pass));
  memset(c.web_pass, 0, sizeof(c.web_pass));
  memset(c.ota_pass, 0, sizeof(c.ota_pass));
  memset(c.mqtt_pass, 0, sizeof(c.mqtt_pass));
  c.crc = configCrc(c);
}

// The settings record as stored (side=4m: the vault's), behind the stored web login. With none stored anyone on the
// network can ask, so the passwords are blanked then.
static void handleBackup() {
  if (!authOk()) return;
  std::unique_ptr<Config> login(new Config);
  const bool guarded = storedLogin(*login);
  if (guarded && !server.authenticate(login->web_user, login->web_pass)) {
    server.requestAuthentication();
    return;
  }
  std::unique_ptr<Config> c(new Config);
  if (!backupRecord(*c, server.arg(F("side")) == "4m")) {
    server.send(404, F("text/plain"), F("there are no stored settings"));
    return;
  }
  if (!guarded) withoutPasswords(*c);
  server.sendHeader(F("Content-Disposition"), F("attachment; filename=minisplitbuddy-settings.bin"));
  server.send_P(200, PSTR("application/octet-stream"), reinterpret_cast<const char *>(c.get()), sizeof(Config));
}

// The checks and the flash writes are in upload.cpp; here the request is checked.
static void handleUpdateUpload() {
  HTTPUpload &u = server.upload();
  if (u.status == UPLOAD_FILE_START) {
    uploadNew();
    if (!originAllowed()) {
      uploadDeny(F("cross-origin request refused"));
      return;
    }
    if (!loggedIn()) {
      uploadDeny(F("not authorized"));
      return;
    }
    discardUpdate();  // before the vault is written: nothing of an earlier file stays staged
    refreshVault();
    uploadBegin(u.contentLength, false);
  } else if (u.status == UPLOAD_FILE_WRITE) {
    uploadData(u.buf, u.currentSize);
  } else if (u.status == UPLOAD_FILE_END) {
    uploadEnd();
  } else if (u.status == UPLOAD_FILE_ABORTED) {
    uploadAbort();
  }
  delay(0);
}

static void handleUpdateDone() {
  if (!originAllowed()) {
    server.send(403, F("text/plain"), F("cross-origin request refused"));
    return;
  }
  if (!loggedIn()) {
    server.requestAuthentication();
    return;
  }
  const bool staged = uploadTake();
  if (uploadError().length() || !staged) {
    String e = uploadError().length() ? uploadError() : String(F("no file received"));
    discardUpdate();
    server.send(500, F("text/plain"), "Not installed: " + e + ". The dongle restarts.");
    scheduleReboot(2000);
    return;
  }
  server.send(200, F("text/plain"), F("Installed. The dongle restarts; keep the power on until it is back."));
  scheduleReboot(1500);
}

static void webSetup() {
  server.collectHeaders("Origin", "Host");
  server.on("/", HTTP_GET, handlePage);
  server.on("/update", HTTP_GET, handlePage);
  server.on("/update", HTTP_POST, handleUpdateDone, handleUpdateUpload);
  server.on("/choose", HTTP_POST, handleChoose);
  server.on("/status", HTTP_GET, handleStatus);
  server.on("/backup", HTTP_GET, handleBackup);
  server.on("/reboot", HTTP_POST, []() {
    if (!authOk()) return;
    server.send(200, F("text/plain"), F("restarting"));
    scheduleReboot(1000);
  });
  server.onNotFound([]() { server.send(404, F("text/plain"), F("not found")); });
  server.begin();
}

// ---------------------------------------------------------------- ArduinoOTA
static void otaSetup() {
  ArduinoOTA.setPort(8266);
  ArduinoOTA.setHostname(cfg.hostname);
  if (cfg.ota_pass[0]) ArduinoOTA.setPassword(cfg.ota_pass);
  ArduinoOTA.setRebootOnSuccess(true);
  ArduinoOTA.onStart([]() {
    refreshVault();
    prepareForFlashWrite();
    // A filesystem image would be written over settings copy B (main.cpp of the regular firmware).
    if (ArduinoOTA.getCommand() == U_FS) Update.end(false);
  });
  // The whole image is stored and Update.end() not yet called: raw and gzip images are both looked at here.
  ArduinoOTA.onProgress([](unsigned int done, unsigned int total) {
    if (done != total || !Update.isRunning() || !Update.isFinished()) return;
    const uint32_t start = imageStagingStart(total);
    if (transitionStagedRefusal(start, total, ESP.getFlashChipRealSize(), ESP.getFlashChipMode(),
                                vaultState() == VAULT_OK) ||
        (imageStagedIsGzip(start) &&
         imageCheckStaged(start, total, -1, ESP.getFlashChipRealSize(), ESP.getFlashChipMode())))
      discardUpdate();
  });
  ArduinoOTA.onError([](ota_error_t) {
    if (flashing) scheduleReboot(1000);
  });
  ArduinoOTA.begin(true);  // also starts mDNS with the hostname
}

void setup() {
  gBootMode = safeModeBegin();
  diagBegin();
  configHoldWrites(true);  // this firmware never writes the settings sectors
  loadSettings(cfg);
  netBegin();
  otaSetup();
  webSetup();
}

void loop() {
  diagSetPhase(PH_OTA);
  ArduinoOTA.handle();
  diagSetPhase(PH_WEB);
  server.handleClient();
  diagSetPhase(PH_NET);
  netLoop();
  diagSetPhase(PH_SAFE);
  safeModeLoop();
  diagLoop();
  if (rebootAt && (int32_t)(millis() - rebootAt) >= 0) {
    diagRecordCause(CAUSE_REBOOT);
    delay(100);
    ESP.restart();
  }
}
