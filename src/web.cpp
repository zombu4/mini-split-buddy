// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// web.cpp - web UI and JSON API (see web.h for the routes).
#include "web.h"
#include "acaux.h"
#include "apiv1.h"
#include "acuart.h"
#include "bridge.h"
#include "cleansched.h"
#include "config.h"
#include "diag.h"
#include "imagecheck.h"
#include "mqtt.h"
#include "netmgr.h"
#include "protodetect.h"
#include "proto/registry.h"
#include "settings.h"
#include "version.h"
#include "web_assets.h"  // generated from web/ by tools/web_embed.py
#include <ESP8266WebServer.h>
#include <ESP8266WiFi.h>
#include <Updater.h>
#include <eboot_command.h>
#include <memory>
#include <time.h>

BootMode gBootMode = BOOT_NORMAL;
static ESP8266WebServer server(80);
static String updateError;
static bool updateStarted = false;  // Update.begin succeeded for this request
static bool updateStaged = false;   // the image is stored, checked and handed to eboot
static bool updateFirstChunk = false;
static uint32_t updateStart = 0;    // flash address the upload is stored at
static ImageCheck updateCheck;

// ---------------------------------------------------------------- small helpers
// A POST that names an Origin other than the address it was sent to comes from another site's page in a browser that
// is on this network: refused. Programs such as curl send no Origin.
static bool originAllowed() {
  return apiOriginAllowed(server.header("Origin").c_str(), server.header("Host").c_str());
}

static bool originOk() {
  if (server.method() != HTTP_POST || originAllowed()) return true;
  server.send(403, F("application/json"), F("{\"error\":\"cross-origin request refused\"}"));
  return false;
}

static bool authOk() {
  if (!originOk()) return false;
  if (!cfg.web_user[0]) return true;
  if (server.authenticate(cfg.web_user, cfg.web_pass)) return true;
  server.requestAuthentication();
  return false;
}

bool webAuthOk() { return authOk(); }

static String jsonEsc(const char *s) {
  String o;
  for (; *s; s++) {
    char c = *s;
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if ((uint8_t)c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", c); o += b; }
    else o += c;
  }
  return o;
}

static String hex(const uint8_t *d, size_t n) {
  String o;
  char b[4];
  for (size_t i = 0; i < n; i++) {
    snprintf(b, sizeof(b), i ? " %02X" : "%02X", d[i]);
    o += b;
  }
  return o;
}

static int parseBool(const String &v) {
  String s = v;
  s.trim();
  s.toLowerCase();
  if (s == "1" || s == "on" || s == "true" || s == "yes") return 1;
  if (s == "0" || s == "off" || s == "false" || s == "no") return 0;
  return -1;
}

// ---------------------------------------------------------------- pages
// The pages are the files of web/, gzipped into web_assets.h by tools/web_embed.py. They fetch their data as JSON and
// build themselves in the browser, so nothing of a page is assembled on the device.

// The factory reset button in the body of the settings page's login refusal (a forgotten login ends there). The hidden
// field "page" makes POST /factory answer with a page to read instead of JSON.
#define FACTORY_FORM_HTML \
  "<form method=\"post\" action=\"/factory\" style=\"display:inline\" " \
  "onsubmit=\"return confirm('Erase all settings?')\"><input type=\"hidden\" name=\"page\" value=\"1\">" \
  "<button>Factory reset</button></form>"

// The two answers to that form.
#define FACTORY_HTML_HEAD \
  "<!DOCTYPE html><meta charset=\"utf-8\"><meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">" \
  "<title>Factory reset</title>"
#define FACTORY_DONE_HTML                                                                                        \
  FACTORY_HTML_HEAD "<h1>All settings are erased</h1><p>The dongle restarts now. If it has no Wi-Fi network "   \
  "built into its firmware that it can join, it opens its setup hotspot, whose name starts with "              \
  "<b>minisplitbuddy-</b> (password <b>minisplitbuddy</b>). Join that hotspot and open "                       \
  "<a href=\"http://192.168.4.1/\">http://192.168.4.1/</a>.</p>"
#define FACTORY_FAILED_HTML                                                                                      \
  FACTORY_HTML_HEAD "<h1>The reset did not succeed</h1><p>A flash write or erase failed, so the stored "       \
  "settings may not be erased. The dongle restarts now. Wait about 20 seconds, then try again.</p>"

// Send one gzipped file from flash with the length overload of send_P (ESP8266WebServer-impl.h:524-528). The core
// adds Content-Encoding by itself only for files it streams (:573-581), so it is set here. The browser keeps the file
// but asks again every time (no-cache); the ETag names the build and the content of web/, so an unchanged file is
// answered with 304. The core collects If-None-Match with every request (ESP8266WebServer-impl.h:647-668).
static void sendAsset(const uint8_t *data, size_t len, PGM_P type) {
  String etag = "\"";
  etag += apiBuildId();
  etag += F("-" WEB_ASSETS_HASH "\"");
  server.sendHeader(F("Cache-Control"), F("no-cache"));
  server.sendHeader(F("ETag"), etag);
  if (server.header(F("If-None-Match")).indexOf(etag) >= 0) {
    // The length of the file, not the 0 the core would put there (ESP8266WebServer-impl.h:455-458).
    server.setContentLength(len);
    server.send(304);
    return;
  }
  server.sendHeader(F("Content-Encoding"), F("gzip"));
  server.send_P(200, type, reinterpret_cast<PGM_P>(data), len);
}

// A route for one of the files, behind the web login.
#define ASSET_ROUTE(path, file, allowed)                                                                 \
  server.on(path, HTTP_GET, []() {                                                                       \
    if (allowed()) sendAsset(WEB_##file, sizeof(WEB_##file), WEB_##file##_TYPE);                         \
  })

// ---------------------------------------------------------------- state JSON
static const char *fanModeName(const AcState &s) {
  if (s.turbo) return "turbo";
  if (s.mute) return "mute";
  return fanName(s.fan);
}

static const char *swingName(const AcState &s) {
  bool v = s.vlouver == 0, h = s.hlouver == 0x00;
  if (v && h) return "both";
  if (v) return "vertical";
  if (h) return "horizontal";
  return "off";
}

// The keys of firmware 1.0.2 that have a meaning for every protocol, filled from the neutral state.
static void neutralLegacyKeys(String &j, const ClimateState &c) {
  if (!c.valid) return;
  const char *mode = apiModeName(c.mode);
  j += ",\"power\":" + String(c.mode != CL_OFF ? "true" : "false");
  j += ",\"mode\":\"" + String(mode) + "\"";
  j += ",\"hvac_mode\":\"" + String(mode) + "\"";
  if (!isnan(c.target)) j += ",\"setpoint\":" + String(c.target, 1);
  j += ",\"fan\":\"" + String(apiFanName(c.fan)) + "\"";
  j += ",\"fan_mode\":\"" + String(apiFanName(c.fan)) + "\"";
  j += ",\"swing\":\"" + String(apiSwingName(c.swing)) + "\"";
  if (!isnan(c.room)) j += ",\"ambient\":" + String(c.room, 1);
  if (!isnan(c.outdoor)) j += ",\"t_outdoor\":" + String(c.outdoor, 1);
  j += ",\"error_byte\":" + String(c.error);
}

String stateJson() {
  const AcState &s = auxState();
  const AcStats &t = auxStats();
  const AcProtocol *p = apiProtocol();
  const bool aux = p && p->id() == PROTO_AUX;
  uint32_t now = millis();
  String j;
  j.reserve(1700);
  j = F("{\"fw\":\"" FW_VERSION "\"");
  j += ",\"hostname\":\"" + jsonEsc(cfg.hostname) + "\"";
  j += ",\"uptime_s\":" + String(now / 1000);
  // Local time from NTP and the time zone (netmgr.cpp); null until the clock has been set.
  const time_t t_now = time(nullptr);
  char when[20] = "";
  if (t_now > 1600000000) strftime(when, sizeof(when), "%Y-%m-%d %H:%M", localtime(&t_now));
  j += ",\"time\":" + (when[0] ? "\"" + String(when) + "\"" : String(F("null")));
  j += ",\"boot_mode\":\"" + String(gBootMode == BOOT_NORMAL ? "normal" : gBootMode == BOOT_SAFE ? "safe" : "safe_defaults") + "\"";
  if (gBootMode != BOOT_NORMAL) j += ",\"crash_count\":" + String(safeModeCrashCount());  // what led to safe mode
  j += ",\"reset_reason\":\"" + String(resetReasonText()) + "\"";
  j += ",\"prev\":" + diagPrevJson();
  j += ",\"prev_text\":\"" + jsonEsc(diagPrevText().c_str()) + "\"";
  j += ",\"wifi_disconnects\":" + String(diagDisconnects());
  j += ",\"free_heap\":" + String(ESP.getFreeHeap());
  j += ",\"wifi\":\"" + jsonEsc(netStatusText().c_str()) + "\"";
  j += ",\"rssi\":" + String(WiFi.RSSI());
  j += ",\"ip\":\"" + WiFi.localIP().toString() + "\"";
  j += ",\"mqtt\":" + String(mqttConnected() ? "true" : "false");
  j += ",\"uart\":\"" + jsonEsc(acUartDescribe().c_str()) + "\"";
  j += ",\"uart_error\":\"" + jsonEsc(acUartError()) + "\"";
  j += ",\"detect\":\"" + jsonEsc(detectStatus().c_str()) + "\"";
  const std::string ignored = settingsIgnoredPins(cfg);  // LED or button pins the UART wiring takes over
  if (!ignored.empty()) j += ",\"pins_ignored\":\"" + jsonEsc(ignored.c_str()) + "\"";
  if (!p) j += F(",\"error\":\"no protocol active\"");
  j += ",\"protocol\":" + (p ? "\"" + String(p->name()) + "\"" : String(F("null")));
  j += ",\"climate\":" + climateJson();
  j += ",\"self_clean_schedule\":" + String(cleanScheduler().json(cfg, t_now, p).c_str());
  j += ",\"link\":" + String(p && p->linkUp() ? "true" : "false");
  if (p && !aux) neutralLegacyKeys(j, p->state());
  j += ",\"last_ping_ago_ms\":" + String(auxLastPingMs() ? now - auxLastPingMs() : 0);
  j += ",\"engine_paused\":" + String(bridgeEnginePaused() ? "true" : "false");
  j += ",\"bridge_client\":\"" + bridgeClientIp() + "\"";
  j += ",\"bridge_dropped\":" + String(bridgeBytesDropped());
  j += ",\"small_valid\":" + String(aux && s.small_valid ? "true" : "false");
  if (aux && s.small_valid) {
    j += ",\"small_age_s\":" + String((now - s.small_ms) / 1000);
    j += ",\"power\":" + String(s.power ? "true" : "false");
    j += ",\"mode\":\"" + String(modeName(s.mode)) + "\"";
    j += ",\"hvac_mode\":\"" + String(s.power ? modeName(s.mode) : "off") + "\"";
    j += ",\"setpoint\":" + String(s.setpoint, 1);
    j += ",\"fan\":\"" + String(fanName(s.fan)) + "\"";
    j += ",\"fan_mode\":\"" + String(fanModeName(s)) + "\"";
    j += ",\"turbo\":" + String(s.turbo ? "true" : "false");
    j += ",\"mute\":" + String(s.mute ? "true" : "false");
    j += ",\"sleep\":" + String(s.sleep ? "true" : "false");
    j += ",\"fahrenheit\":" + String(s.fahrenheit ? "true" : "false");
    j += ",\"vertical_louver\":" + String(s.vlouver);
    j += ",\"horizontal_louver\":" + String(s.hlouver);
    j += ",\"swing\":\"" + String(swingName(s)) + "\"";
    j += ",\"health\":" + String(s.health ? "true" : "false");
    j += ",\"health_status\":" + String(s.health_status ? "true" : "false");
    j += ",\"clean\":" + String(s.clean ? "true" : "false");
    j += ",\"display\":" + String(s.display ? "true" : "false");
    j += ",\"mildew\":" + String(s.mildew ? "true" : "false");
    j += ",\"power_limit\":" + String(s.powlim_on ? "true" : "false");
    j += ",\"power_limit_value\":" + String(s.powlim_val);
    j += ",\"small_raw\":\"" + hex(s.small_body, 15) + "\"";
  }
  j += ",\"big_valid\":" + String(aux && s.big_valid ? "true" : "false");
  if (aux && s.big_valid) {
    j += ",\"big_age_s\":" + String((now - s.big_ms) / 1000);
    j += ",\"inverter\":" + String(s.inverter ? "true" : "false");
    j += ",\"ambient\":" + String(s.ambient, 1);
    j += ",\"t_inbound\":" + String(s.t_inbound);
    j += ",\"t_outdoor\":" + String(s.t_outdoor);
    j += ",\"t_outbound\":" + String(s.t_outbound);
    j += ",\"t_compressor\":" + String(s.t_compressor);
    j += ",\"inverter_power\":" + String(s.inverter_power);
    j += ",\"real_fan\":" + String(s.real_fan);
    j += ",\"defrost\":" + String(s.defrost ? "true" : "false");
    j += ",\"error_byte\":" + String(s.error_byte);
    j += ",\"big_raw\":\"" + hex(s.big_body, s.big_len) + "\"";
  }
  j += ",\"stats\":{\"rx_frames\":" + String(t.rx_frames) + ",\"rx_crc_errors\":" + String(t.rx_crc_errors) +
       ",\"rx_timeouts\":" + String(t.rx_timeouts) + ",\"rx_junk_bytes\":" + String(t.rx_junk_bytes) +
       ",\"tx_frames\":" + String(t.tx_frames) + ",\"pings\":" + String(t.pings) + ",\"poll_ok\":" + String(t.poll_ok) +
       ",\"poll_timeouts\":" + String(t.poll_timeouts) + ",\"cmd_ok\":" + String(t.cmd_ok) +
       ",\"cmd_failed\":" + String(t.cmd_failed) + ",\"bridge_to_ac\":" + String(bridgeBytesToAc()) +
       ",\"bridge_from_ac\":" + String(bridgeBytesFromAc()) + "}}";
  return j;
}

// ---------------------------------------------------------------- commands
bool parseCommandField(const String &keyIn, const String &valIn, AcCommand &c, String &err) {
  const String key(apiCurrentKey(keyIn.c_str()));  // the abbreviated key names of 1.0.2 are still taken
  String val = valIn;
  val.trim();
  String v = val;
  v.toLowerCase();
  const AcState &s = auxPendingState();  // a queued louver position counts when swing keeps it
  auto boolField = [&](int8_t &dst) -> bool {
    int b = parseBool(val);
    if (b < 0) { err = "bad value for " + keyIn; return false; }
    dst = b;
    return true;
  };
  if (key == "power") return boolField(c.power);
  if (key == "mode") {
    if (v == "off") { c.power = 0; return true; }
    if (v == "auto" || v == "heat_cool") c.mode = MODE_AUTO;
    else if (v == "cool") c.mode = MODE_COOL;
    else if (v == "dry") c.mode = MODE_DRY;
    else if (v == "heat") c.mode = MODE_HEAT;
    else if (v == "fan_only" || v == "fan") c.mode = MODE_FAN;
    else { err = F("bad mode"); return false; }
    return true;
  }
  if (key == "temperature" || key == "setpoint") {
    char *end = nullptr;
    float t = strtof(val.c_str(), &end);
    if (end == val.c_str()) { err = F("bad temperature"); return false; }
    c.setpoint = t;
    return true;
  }
  if (key == "fan") {
    if (v == "auto") c.fan = FAN_AUTO;
    else if (v == "low") c.fan = FAN_LOW;
    else if (v == "medium") c.fan = FAN_MEDIUM;
    else if (v == "high") c.fan = FAN_HIGH;
    else if (v == "turbo") c.turbo = 1;
    else if (v == "mute" || v == "quiet") c.mute = 1;
    else { err = F("bad fan"); return false; }
    return true;
  }
  if (key == "swing") {
    // aux.h:3267-3306: keep a fixed vertical position when vertical swing stops, 7 (stop) if it was swinging.
    int8_t keepV = (s.small_valid && s.vlouver != 0) ? s.vlouver : 7;
    if (v == "off") { c.hswing = 0; c.vlouver = keepV; }
    else if (v == "both") { c.hswing = 1; c.vlouver = 0; }
    else if (v == "vertical") { c.hswing = 0; c.vlouver = 0; }
    else if (v == "horizontal") { c.hswing = 1; c.vlouver = keepV; }
    else { err = F("bad swing"); return false; }
    return true;
  }
  if (key == "vertical_louver") {
    // One digit: toInt() would read any other text as 0, which is swing.
    if (val.length() != 1 || val[0] < '0' || val[0] > '7' || val[0] == '6') {
      err = F("bad vertical_louver (0..5, 7)");
      return false;
    }
    c.vlouver = val[0] - '0';
    return true;
  }
  if (key == "horizontal_swing") return boolField(c.hswing);
  if (key == "turbo") return boolField(c.turbo);
  if (key == "mute") return boolField(c.mute);
  if (key == "sleep") return boolField(c.sleep);
  if (key == "fahrenheit") return boolField(c.fahrenheit);
  if (key == "health") return boolField(c.health);
  if (key == "clean") return boolField(c.clean);
  if (key == "display") return boolField(c.display);
  if (key == "mildew") return boolField(c.mildew);
  if (key == "power_limit") return boolField(c.powlim_on);
  if (key == "power_limit_value") {
    char *end = nullptr;
    const long n = strtol(val.c_str(), &end, 10);
    if (end == val.c_str() || *end || n < 30 || n > 100) { err = F("bad power_limit_value (30..100)"); return false; }
    c.powlim_val = n;
    return true;
  }
  err = "unknown key " + key;
  return false;
}

static void handleApiCmd() {
  if (!authOk()) return;
  std::vector<JsonField> fields;
  for (int i = 0; i < server.args(); i++) {
    String k = server.argName(i);
    if (k == "plain") continue;
    fields.push_back(JsonField{k.c_str(), J_TEXT, server.arg(i).c_str()});
  }
  String err;
  int status = apiKeyCommand(fields, err);
  if (status != 200) {
    server.send(status, F("application/json"), "{\"error\":\"" + jsonEsc(err.c_str()) + "\"}");
    return;
  }
  server.send(200, F("application/json"), F("{\"queued\":true}"));
}

static void handleApiRaw() {
  if (!authOk()) return;
  if (gBootMode != BOOT_NORMAL) { server.send(409, F("application/json"), F("{\"error\":\"safe mode\"}")); return; }
  const AcProtocol *active = apiProtocol();
  if (!active || active->id() != PROTO_AUX) {
    server.send(409, F("application/json"), active ? F("{\"error\":\"raw frames are AUX only\"}")
                                                   : F("{\"error\":\"no protocol active\"}"));
    return;
  }
  if (bridgeEnginePaused()) {
    server.send(409, F("application/json"), F("{\"error\":\"TCP bridge connected\"}"));
    return;
  }
  // Without the engine or the port nothing is transmitted, so nothing is reported as queued.
  if (!cfg.aux_enabled) { server.send(409, F("application/json"), F("{\"error\":\"AUX engine disabled\"}")); return; }
  if (!acUartActive()) { server.send(409, F("application/json"), F("{\"error\":\"AC UART not open\"}")); return; }
  if (!acUartCanSend()) { server.send(409, F("application/json"), F("{\"error\":\"no TX pin\"}")); return; }
  uint8_t type = 0, n = 0;
  uint8_t body[RAW_BODY_MAX];
  const char *bad = settingsParseRaw(server.arg("type").c_str(), server.arg("body").c_str(), type, body, n);
  if (bad) { server.send(400, F("application/json"), "{\"error\":\"" + jsonEsc(bad) + "\"}"); return; }
  // The bridge pause and a missing TX pin are refused above; what auxSendRaw() still refuses is listen only, which
  // only protocol detection sets (protodetect.cpp).
  if (!auxSendRaw(body, n, type)) {
    server.send(409, F("application/json"), F("{\"error\":\"listen only: protocol detection running\"}"));
    return;
  }
  server.send(200, F("application/json"), F("{\"queued\":true}"));
}

static void handleApiLog() {
  if (!authOk()) return;
  String j = "[";
  for (size_t i = 0; i < auxLogCount(); i++) {
    const AuxLogEntry &e = auxLogAt(i);
    if (i) j += ',';
    j += "{\"ms\":" + String(e.ms) + ",\"dir\":\"" + String(e.dir) + "\",\"hex\":\"" + hex(e.data, e.len) + "\"}";
  }
  j += "]";
  server.send(200, F("application/json"), j);
}

// ---------------------------------------------------------------- settings
// The fields, their parsing, their checks and their description are in settings.cpp; here they are served and saved.

// The record the settings page and /api/config show and change. With the compiled defaults in use (safe mode after
// six crash resets) it is the stored one, so that saving one field does not replace all the others.
static void settingsRecord(Config &c) {
  if (gBootMode != BOOT_SAFE_DEFAULTS || !configReadStored(c)) c = cfg;
}

// The stored settings stay behind their own web login when the compiled defaults (no login) are running.
static bool settingsAuthOk() {
  if (!originOk()) return false;
  if (gBootMode == BOOT_SAFE_DEFAULTS) {
    std::unique_ptr<Config> s(new Config);
    if (configReadStored(*s) && s->web_user[0]) {
      if (server.authenticate(s->web_user, s->web_pass)) return true;
      // The third argument is the body of the 401 answer (ESP8266WebServer-impl.h:215-230); the browser shows it
      // when the login prompt is cancelled.
      server.requestAuthentication(BASIC_AUTH, nullptr,
                                   String(F("<!DOCTYPE html><meta charset=\"utf-8\"><title>Login required</title>"
                                            "<p>The stored web login is needed. If it is forgotten, a factory reset "
                                            "erases all settings.</p>" FACTORY_FORM_HTML)));
      return false;
    }
  }
  return authOk();
}

// The addresses in use on the station interface (localIP, gatewayIP, subnetMask, dnsIP:
// libraries/ESP8266WiFi/src/ESP8266WiFiSTA.h).
static LiveNet liveNet() {
  LiveNet l;
  l.valid = netStaConnected();
  if (!l.valid) return l;
  const IPAddress a[4] = {WiFi.localIP(), WiFi.gatewayIP(), WiFi.subnetMask(), WiFi.dnsIP(0)};
  uint8_t *const d[4] = {l.ip, l.gateway, l.netmask, l.dns};
  for (int k = 0; k < 4; k++)
    for (int i = 0; i < 4; i++) d[k][i] = a[k][i];
  return l;
}

// GET /api/v1/settings: the description the settings page builds its form from, sent chunk by chunk so that the
// document never exists in RAM as a whole.
static void handleSettingsDescription() {
  if (!settingsAuthOk()) return;
  std::unique_ptr<Config> c(new Config);
  settingsRecord(*c);
  const IPAddress second = WiFi.dnsIP(1);
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, F("application/json"), "");
  server.sendContent(("{\"groups\":" + settingsDescribeGroups() + ",\"fields\":[").c_str());
  for (size_t i = 0; i < SETTINGS_NFIELDS; i++)
    server.sendContent(((i ? "," : "") + settingsDescribeField(i)).c_str());
  server.sendContent(settingsDescribeTail(*c, liveNet(), second.isSet() ? second.toString().c_str() : "",
                                          gBootMode == BOOT_SAFE_DEFAULTS).c_str());
  server.sendContent("");  // the closing chunk
}

static void sendSaveError(int status, const char *err) {
  server.send(status, F("application/json"), "{\"error\":\"" + jsonEsc(err) + "\"}");
}

// POST /api/config: form fields (the settings page posts the changed ones only), or the JSON object that
// GET /api/config returns. Fields that are not sent stay as they are.
static void saveFromRequest() {
  std::vector<JsonField> in;
  String body = server.arg(F("plain"));
  body.trim();
  if (body.startsWith("{")) {
    std::string why;
    if (!apiParseObject(body.c_str(), in, why)) {
      sendSaveError(400, why.c_str());
      return;
    }
  } else {
    for (int i = 0; i < server.args(); i++) {
      if (server.argName(i) == "plain") continue;
      in.push_back(JsonField{server.argName(i).c_str(), J_TEXT, server.arg(i).c_str()});
    }
  }
  std::unique_ptr<Config> before(new Config), n(new Config);
  settingsRecord(*before);
  *n = *before;
  const SettingsResult r = settingsApply(*before, *n, in, server.hasArg("_form"), liveNet());
  if (r.error.length()) {
    sendSaveError(400, r.error.c_str());
    return;
  }
  if (!configWrite(*n)) {
    sendSaveError(500, "flash write failed");
    return;
  }
  // With the compiled defaults running, the save changes flash only.
  if (gBootMode != BOOT_SAFE_DEFAULTS) cfg = *n;
  String applyError;  // why a restarted part is not running
  if (r.reboot) {
    scheduleReboot(1500);
  } else {
    applySettings(r.apply);  // nothing is restarted in safe mode or during an update
    if (gBootMode == BOOT_NORMAL && (r.apply & (SET_APPLY_UART | SET_APPLY_PINS))) {
      if (flashWriteActive()) applyError = F("an update is running");
      else if (acUartError()[0]) applyError = acUartError();
      else if ((r.apply & SET_APPLY_UART) && cfg.proto_detected == 1 && protoById(static_cast<ProtoId>(cfg.protocol)) &&
               !protoActive())
        applyError = F("the protocol module is not running");
    }
  }

  const bool later = !r.reboot && gBootMode != BOOT_NORMAL;
  String j = String(F("{\"saved\":true,\"reboot\":")) + (r.reboot ? "true" : "false");
  if (later) j += F(",\"applied\":false,\"detail\":\"takes effect after a reboot into normal mode\"");
  if (applyError.length()) j += ",\"applied\":false,\"detail\":\"" + jsonEsc(applyError.c_str()) + "\"";
  server.send(200, F("application/json"), j + "}");
}

static void handleApiConfigGet() {
  if (!settingsAuthOk()) return;
  std::unique_ptr<Config> c(new Config);
  settingsRecord(*c);
  server.send(200, F("application/json"), settingsConfigDocument(*c).c_str());
}

// ---------------------------------------------------------------- firmware update
// The free space behind the running sketch (cores/esp8266/Esp.cpp:623-634) less one sector, in whole sectors: the
// largest size the upload handler asks Update.begin() for, and the limit the update page shows.
uint32_t updateRoom() { return (ESP.getFreeSketchSpace() - 0x1000) & 0xFFFFF000; }

void discardUpdate() {
  // end(false) gives up an unfinished update, but stores the eboot command for one that has all its bytes
  // (Updater.cpp:237), so the command is cleared afterwards in either case.
  if (Update.isRunning()) Update.end(false);
  eboot_command_clear();
}

static void updateRefuse(const String &why) {
  updateError = why;
  discardUpdate();
}

static void handleUpdateUpload() {
  HTTPUpload &u = server.upload();
  if (u.status == UPLOAD_FILE_START) {
    updateError = "";
    updateStarted = false;
    updateStaged = false;
    // Both before anything is stopped or written.
    if (!originAllowed()) {
      updateError = F("cross-origin request refused");
      return;
    }
    if (cfg.web_user[0] && !server.authenticate(cfg.web_user, cfg.web_pass)) {
      updateError = F("not authorized");
      return;
    }
    discardUpdate();  // an earlier file of the same request
    prepareForFlashWrite();
    // The request length (ESP8266WebServer.h:77) is a little more than the file. Reserving that much instead of all
    // the free space stores the upload as high as possible, which leaves eboot the most room to unpack a gzip image.
    uint32_t size = updateRoom();
    if (u.contentLength && u.contentLength < size) size = u.contentLength;
    if (!Update.begin(size, U_FLASH)) {
      updateError = "begin failed: " + Update.getErrorString();
      return;
    }
    updateStart = imageStagingStart(size);
    updateCheck.begin();
    updateStarted = true;
    updateFirstChunk = true;
  } else if (u.status == UPLOAD_FILE_WRITE) {
    if (!updateStarted || updateError.length()) return;
    if (updateFirstChunk) {
      updateFirstChunk = false;
      // Anything that is not an ESP8266 image for this chip is refused before it is written.
      const char *why = imageHeaderError(u.buf, u.currentSize, ESP.getFlashChipRealSize(), ESP.getFlashChipMode());
      if (why) {
        updateRefuse(why);
        return;
      }
    }
    updateCheck.add(u.buf, u.currentSize);
    if (Update.write(u.buf, u.currentSize) != u.currentSize) updateRefuse("write failed: " + Update.getErrorString());
  } else if (u.status == UPLOAD_FILE_END) {
    if (!updateStarted || updateError.length()) return;
    // What was received, before Update.end hands anything to eboot.
    if (const char *why = updateCheck.finish(updateStart)) {
      updateRefuse(why);
      return;
    }
    if (!Update.end(true)) {
      updateRefuse("verify failed: " + Update.getErrorString());
      return;
    }
    // What is now in flash. The last part is written by end(), so this runs after it; the command for eboot is held
    // back until the stored image has passed.
    const int mode = updateCheck.gzip() ? -1 : updateCheck.modeByte();
    if (const char *why = imageCheckHeldBack(updateStart, updateCheck.length(), mode, ESP.getFlashChipRealSize(),
                                             ESP.getFlashChipMode())) {
      updateRefuse(String(F("stored image: ")) + why);
      return;
    }
    updateStaged = true;
  } else if (u.status == UPLOAD_FILE_ABORTED) {
    if (updateStarted) updateRefuse(F("upload aborted"));
    // The done handler does not run after an abort; restore the stopped services.
    if (flashWriteActive()) scheduleReboot(2000);
  }
  delay(0);
}

// The answer of POST /update, /reboot, /safemode and /factory: {"ok":true} or {"ok":false}, with the text under
// "detail" (what happens next) or "error" (why not).
static void sendResult(int status, bool ok, const char *key, const String &text) {
  String j = ok ? F("{\"ok\":true") : F("{\"ok\":false");
  if (text.length()) j += String(",\"") + key + "\":\"" + jsonEsc(text.c_str()) + "\"";
  server.send(status, F("application/json"), j + "}");
}

static void handleUpdateDone() {
  if (!originAllowed()) {
    sendResult(403, false, "error", F("cross-origin request refused"));
    return;
  }
  if (cfg.web_user[0] && !server.authenticate(cfg.web_user, cfg.web_pass)) {
    server.requestAuthentication();
    return;
  }
  const bool staged = updateStaged;
  updateStaged = false;
  updateStarted = false;
  if (updateError.length() || !staged) {
    String e = updateError.length() ? updateError : String(F("no file received"));
    discardUpdate();
    if (flashWriteActive()) e += F("; the dongle restarts to restore normal operation");
    sendResult(500, false, "error", e);
    // The UART engine was stopped for the write; a reboot restores everything cleanly.
    if (flashWriteActive()) scheduleReboot(2000);
    return;
  }
  sendResult(200, true, "", String());
  scheduleReboot(1500);
}

// ---------------------------------------------------------------- maintenance
static void handleReboot() {
  if (!authOk()) return;
  sendResult(200, true, "detail", F("restarting"));
  scheduleReboot(1000);
}

static void handleSafeMode() {
  if (!authOk()) return;
  safeModeForceNext();
  sendResult(200, true, "detail", F("restarting into safe mode"));
  scheduleReboot(1000);
}

static void handleFactory() {
  if (!authOk()) return;
  const bool done = configFactoryReset();
  if (server.hasArg(F("page")))  // the form of FACTORY_FORM_HTML: a person reads the answer
    server.send(done ? 200 : 500, F("text/html; charset=utf-8"), done ? F(FACTORY_DONE_HTML) : F(FACTORY_FAILED_HTML));
  else if (done)
    sendResult(200, true, "detail", F("settings erased (defaults written), restarting"));
  else
    sendResult(500, false, "error",
               F("a flash write or erase did not succeed, the stored settings may not be erased; restarting"));
  scheduleReboot(1500);
}

// The user asked for detection: listen, then send the read-only status queries. Returns why it was refused, nullptr if
// it started: safe mode and a flash write keep the UART closed, and a TCP bridge client owns the line.
static const char *startDetection() {
  if (gBootMode != BOOT_NORMAL || flashWriteActive()) return "safe mode or update running";
  if (bridgeEnginePaused()) return "TCP bridge connected";
  detectStart(true);
  return nullptr;
}

// ---------------------------------------------------------------- setup
void webBegin() {
  server.collectHeaders("Origin", "Host");  // for originAllowed()
  server.addHook([](const String &, const String &, WiFiClient *, ESP8266WebServer::ContentTypeFunction) {
    diagNoteHttp();  // time of the last request, kept in the run record
    return ESP8266WebServer::CLIENT_REQUEST_CAN_CONTINUE;
  });
  ASSET_ROUTE("/", index_html, authOk);
  ASSET_ROUTE("/app.css", app_css, authOk);
  ASSET_ROUTE("/common.js", common_js, authOk);
  ASSET_ROUTE("/app.js", app_js, authOk);
  ASSET_ROUTE("/settings", settings_html, settingsAuthOk);
  ASSET_ROUTE("/settings.js", settings_js, settingsAuthOk);
  ASSET_ROUTE("/update", update_html, authOk);
  ASSET_ROUTE("/update.js", update_js, authOk);
  ASSET_ROUTE("/log", log_html, authOk);
  ASSET_ROUTE("/log.js", log_js, authOk);
  server.on("/update", HTTP_POST, handleUpdateDone, handleUpdateUpload);
  server.on("/reboot", HTTP_POST, handleReboot);
  server.on("/safemode", HTTP_POST, handleSafeMode);
  server.on("/factory", HTTP_POST, handleFactory);
  apiBegin(server);
  server.on("/api/v1/settings", HTTP_GET, handleSettingsDescription);
  server.on("/api/state", HTTP_GET, []() { if (authOk()) server.send(200, F("application/json"), stateJson()); });
  server.on("/api/cmd", HTTP_POST, handleApiCmd);
  server.on("/api/raw", HTTP_POST, handleApiRaw);
  server.on("/api/log", HTTP_GET, handleApiLog);
  server.on("/api/detect", HTTP_POST, []() {
    if (!authOk()) return;
    if (const char *why = startDetection()) {
      server.send(409, F("application/json"), String(F("{\"error\":\"")) + why + "\"}");
      return;
    }
    server.send(200, F("application/json"), F("{\"detecting\":true}"));
  });
  server.on("/api/config", HTTP_GET, handleApiConfigGet);
  server.on("/api/config", HTTP_POST, []() { if (settingsAuthOk()) saveFromRequest(); });
  server.on("/api/reboot", HTTP_POST, []() {
    if (!authOk()) return;
    server.send(200, F("application/json"), F("{\"reboot\":true}"));
    scheduleReboot(1000);
  });
  server.onNotFound([]() { server.send(404, F("text/plain"), F("not found")); });
  server.begin();
}

void webLoop() { server.handleClient(); }
