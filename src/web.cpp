// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// web.cpp - web UI and JSON API (see web.h for the routes).
#include "web.h"
#include "boot.h"
#include "upload.h"
#include "acaux.h"
#include "apiv1.h"
#include "acuart.h"
#include "bridge.h"
#include "cleansched.h"
#include "cloud.h"
#include "tzrule.h"
#include "config.h"
#include "diag.h"
#include "mqtt.h"
#include "netmgr.h"
#include "protodetect.h"
#include "proto/registry.h"
#include "settings.h"
#include "version.h"
#include "vault.h"
#include "online.h"
#include "signing.h"
#include "busyweb.h"
#include "web_assets.h"  // generated from web/ by tools/web_embed.py
#include "hal/http.h"
#include "hal/station.h"
#include "hal/sys.h"
#include "hal/wallclock.h"
#include "hal/wifi.h"
#include <memory>
#include <time.h>
// Named here so that PlatformIO's library finder reaches the project's copy of the web server (lib/).
#ifdef ARDUINO_ARCH_ESP8266
#include <ESP8266WebServer.h>
#else
#include <MsbWebServer.h>
#endif

BootMode gBootMode = BOOT_NORMAL;
static hal::http::Server server(80);

// ---------------------------------------------------------------- small helpers
// A POST that names an Origin other than the address it was sent to comes from another site's page in a browser that
// is on this network: refused. Programs such as curl send no Origin.
static bool originAllowed() {
  return apiOriginAllowed(server.header("Origin").c_str(), server.header("Host").c_str());
}

// Every request that changes something also needs a Host that names the dongle (apiHostAllowed): to the browser, a
// page of another site whose own name is re-pointed at the dongle is not another origin, and where no login is set it
// would need none.
static String hostRefusal() {
  return F("open this page by the dongle's IP address (or name.local)");
}
static bool hostAllowed() {
  return apiHostAllowed(server.header("Host").c_str(), cfg.hostname);
}

// Pages and documents (GET) are served under any name.
static bool originOk() {
  if (server.method() != HTTP_POST) return true;
  if (!originAllowed()) {
    server.send(403, F("application/json"), F("{\"error\":\"cross-origin request refused\"}"));
    return false;
  }
  if (!hostAllowed()) {
    server.send(403, F("application/json"), String(F("{\"error\":\"")) + hostRefusal() + "\"}");
    return false;
  }
  return true;
}

static bool authOk() {
  if (!originOk()) return false;
  if (!cfg.web_user[0]) return true;
  if (server.authenticate(cfg.web_user, cfg.web_pass)) return true;
  server.requestAuthentication();
  return false;
}

bool webAuthOk() { return authOk(); }

// While a download is installed, settings, restarts and a factory reset wait. True after answering 409.
static bool onlineRefuses() {
  if (!onlineActive()) return false;
  server.send(409, F("application/json"), F("{\"ok\":false,\"error\":\"an online update is running\"}"));
  return true;
}
static bool uploadBlocked = false;  // the request being received began while an install was under way or pending
static bool restartPending = false;  // a good upload has been answered and waits for its restart
bool webRestartPending() { return restartPending; }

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
  hal::http::sendFlashBody(server, 200, type, data, len);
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

// Members of stateJson(): head is ,"name": and each helper appends it with its value. One function each keeps the
// String temporaries out of the many places that add a member.
static void addBool(String &j, const char *head, bool v) {
  j += head;
  j += v ? "true" : "false";
}
static void addInt(String &j, const char *head, long v) {
  j += head;
  j += String(v);
}
static void addCount(String &j, const char *head, unsigned long v) {
  j += head;
  j += String(v);
}
static void addTenths(String &j, const char *head, float v) {
  j += head;
  j += String(v, 1);
}
// v is put between quotes as it is.
static void addText(String &j, const char *head, const char *v) {
  j += head;
  j += '"';
  j += v;
  j += '"';
}

// The keys of firmware 1.0.2 that have a meaning for every protocol, filled from the neutral state.
static void neutralLegacyKeys(String &j, const ClimateState &c) {
  if (!c.valid) return;
  const char *mode = apiModeName(c.mode);
  addBool(j, ",\"power\":", c.mode != CL_OFF);
  addText(j, ",\"mode\":", mode);
  addText(j, ",\"hvac_mode\":", mode);
  if (!isnan(c.target)) addTenths(j, ",\"setpoint\":", c.target);
  addText(j, ",\"fan\":", apiFanName(c.fan));
  addText(j, ",\"fan_mode\":", apiFanName(c.fan));
  addText(j, ",\"swing\":", apiSwingName(c.swing));
  if (!isnan(c.room)) addTenths(j, ",\"ambient\":", c.room);
  if (!isnan(c.outdoor)) addTenths(j, ",\"t_outdoor\":", c.outdoor);
  if (!c.errorKnown) {
    j += F(",\"error_byte\":null");
    return;
  }
  addCount(j, ",\"error_byte\":", c.error);
}

// The module's readings beyond the neutral state, under the names the AUX keys below use where the quantity is the
// same; a reading it does not have is left out. Half degrees are kept.
static void addReadings(String &j, const AcProtocol &p) {
  UnitReadings r;
  p.readings(r);
  if (!isnan(r.coilIndoor)) addTenths(j, ",\"t_inbound\":", r.coilIndoor);
  if (!isnan(r.coilOutdoor)) addTenths(j, ",\"t_outbound\":", r.coilOutdoor);
  if (!isnan(r.discharge)) addTenths(j, ",\"t_discharge\":", r.discharge);
  if (r.compressorHz >= 0) addInt(j, ",\"compressor_hz\":", r.compressorHz);
  if (r.compressorTargetHz >= 0) addInt(j, ",\"compressor_target_hz\":", r.compressorTargetHz);
  if (r.compressorAmps >= 0) addInt(j, ",\"compressor_amps\":", r.compressorAmps);
  if (r.supplyVolts >= 0) addInt(j, ",\"supply_volts\":", r.supplyVolts);
  if (r.outdoorFanRpm >= 0) addInt(j, ",\"outdoor_fan_rpm\":", r.outdoorFanRpm);
  if (r.outdoorPowerW >= 0) addInt(j, ",\"outdoor_power_w\":", r.outdoorPowerW);
  if (r.indoorFanTargetRpm >= 0) addInt(j, ",\"indoor_fan_target_rpm\":", r.indoorFanTargetRpm);
  if (r.indoorFanRpm >= 0) addInt(j, ",\"indoor_fan_rpm\":", r.indoorFanRpm);
  if (r.humidity >= 0) addInt(j, ",\"humidity\":", r.humidity);
  if (r.defrost >= 0) addBool(j, ",\"defrost\":", r.defrost);
  if (r.filterAlert >= 0) addBool(j, ",\"filter_alert\":", r.filterAlert);
  if (r.targetHumidity >= 0) addInt(j, ",\"target_humidity\":", r.targetHumidity);
  if (r.display >= 0) addBool(j, ",\"display\":", r.display);
  if (r.followMe >= 0) addBool(j, ",\"follow_me\":", r.followMe);
}

String stateJson() {
  const AcState &s = auxState();
  const AcStats &t = auxStats();
  const AcProtocol *p = apiProtocol();
  const bool aux = p && p->id() == PROTO_AUX;
  uint32_t now = millis();
  String j;
  j.reserve(1850);
  j = F("{\"fw\":\"" FW_VERSION "\"");
  addText(j, ",\"hostname\":", jsonEsc(cfg.hostname).c_str());
  addCount(j, ",\"uptime_s\":", now / 1000);
  // Local time from NTP and the time zone (netmgr.cpp); null until the clock has been set.
  const time_t t_now = hal::wallclock::now();
  char when[24] = "";
  if (t_now > 1600000000) timeText(*localtime(&t_now), when);
  if (when[0]) addText(j, ",\"time\":", when);
  else j += F(",\"time\":null");
  addText(j, ",\"boot_mode\":", gBootMode == BOOT_NORMAL ? "normal" : gBootMode == BOOT_SAFE ? "safe" : "safe_defaults");
  if (gBootMode != BOOT_NORMAL) addCount(j, ",\"crash_count\":", safeModeCrashCount());  // what led to safe mode
  addText(j, ",\"reset_reason\":", String(resetReasonText()).c_str());
  j += ",\"prev\":";
  j += diagPrevJson();
  addText(j, ",\"prev_text\":", jsonEsc(diagPrevText().c_str()).c_str());
  addCount(j, ",\"wifi_disconnects\":", diagDisconnects());
  addCount(j, ",\"free_heap\":", hal::sys::freeHeap());
  if (const uint32_t block = hal::sys::maxFreeBlock()) addCount(j, ",\"max_free_block\":", block);
  addCount(j, ",\"cpu_mhz\":", hal::sys::cpuMhz());
  addBool(j, ",\"wifi_sleep_off\":", hal::station::sleepOff());
  addText(j, ",\"wifi\":", jsonEsc(netStatusText().c_str()).c_str());
  addInt(j, ",\"rssi\":", hal::station::rssi());
  addText(j, ",\"ip\":", hal::station::localIpText().c_str());
  addBool(j, ",\"mqtt\":", mqttConnected());
  addText(j, ",\"uart\":", jsonEsc(acUartDescribe().c_str()).c_str());
  addText(j, ",\"uart_error\":", jsonEsc(acUartError()).c_str());
  addText(j, ",\"detect\":", jsonEsc(detectStatus().c_str()).c_str());
  const std::string ignored = settingsIgnoredPins(cfg);  // LED or button pins the UART wiring takes over
  if (!ignored.empty()) addText(j, ",\"pins_ignored\":", jsonEsc(ignored.c_str()).c_str());
  if (!p) j += F(",\"error\":\"no protocol active\"");
  if (p) addText(j, ",\"protocol\":", p->name());
  else j += F(",\"protocol\":null");
  j += ",\"climate\":";
  j += climateJson();
  j += ",\"self_clean_schedule\":";
  j += cleanScheduler().json(cfg, t_now, p).c_str();
  addBool(j, ",\"link\":", p && p->linkUp());
  if (p && !aux) {
    neutralLegacyKeys(j, p->state());
    addReadings(j, *p);
  }
  addCount(j, ",\"last_ping_ago_ms\":", auxLastPingMs() ? now - auxLastPingMs() : 0);
  addBool(j, ",\"engine_paused\":", bridgeEnginePaused());
  addText(j, ",\"bridge_client\":", bridgeClientIp().c_str());
  addCount(j, ",\"bridge_dropped\":", bridgeBytesDropped());
  addBool(j, ",\"small_valid\":", aux && s.small_valid);
  if (aux && s.small_valid) {
    addCount(j, ",\"small_age_s\":", (now - s.small_ms) / 1000);
    addBool(j, ",\"power\":", s.power);
    addText(j, ",\"mode\":", modeName(s.mode));
    addText(j, ",\"hvac_mode\":", s.power ? modeName(s.mode) : "off");
    addTenths(j, ",\"setpoint\":", s.setpoint);
    addText(j, ",\"fan\":", fanName(s.fan));
    addText(j, ",\"fan_mode\":", fanModeName(s));
    addBool(j, ",\"turbo\":", s.turbo);
    addBool(j, ",\"mute\":", s.mute);
    addBool(j, ",\"sleep\":", s.sleep);
    addBool(j, ",\"fahrenheit\":", s.fahrenheit);
    addCount(j, ",\"vertical_louver\":", s.vlouver);
    addCount(j, ",\"horizontal_louver\":", s.hlouver);
    addText(j, ",\"swing\":", swingName(s));
    addBool(j, ",\"health\":", s.health);
    addBool(j, ",\"health_status\":", s.health_status);
    addBool(j, ",\"clean\":", s.clean);
    addBool(j, ",\"display\":", s.display);
    addBool(j, ",\"mildew\":", s.mildew);
    addBool(j, ",\"power_limit\":", s.powlim_on);
    addCount(j, ",\"power_limit_value\":", s.powlim_val);
    addText(j, ",\"small_raw\":", hex(s.small_body, 15).c_str());
  }
  addBool(j, ",\"big_valid\":", aux && s.big_valid);
  if (aux && s.big_valid) {
    addCount(j, ",\"big_age_s\":", (now - s.big_ms) / 1000);
    // What the big status carries is null, the error code too, once that status is old (auxBigFresh).
    const bool fresh = auxBigFresh(s, now, cfg.poll_ms);
    if (fresh) {
      addBool(j, ",\"inverter\":", s.inverter);
      addTenths(j, ",\"ambient\":", s.ambient);
      addInt(j, ",\"t_inbound\":", s.t_inbound);
      addInt(j, ",\"t_outdoor\":", s.t_outdoor);
      addInt(j, ",\"t_outbound\":", s.t_outbound);
      addInt(j, ",\"t_compressor\":", s.t_compressor);
      addCount(j, ",\"inverter_power\":", s.inverter_power);
      addCount(j, ",\"real_fan\":", s.real_fan);
      addBool(j, ",\"defrost\":", s.defrost);
      addCount(j, ",\"error_byte\":", s.error_byte);
    }
    else {
      j += F(",\"inverter\":null,\"ambient\":null,\"t_inbound\":null,\"t_outdoor\":null,\"t_outbound\":null,"
             "\"t_compressor\":null,\"inverter_power\":null,\"real_fan\":null,\"defrost\":null,\"error_byte\":null");
      // With the unit off, what it sent last stays readable, in a member of its own: no reader takes it for current.
      if (s.small_valid && !s.power) {
        addInt(j, ",\"big_last\":{\"t_inbound\":", s.t_inbound);
        addInt(j, ",\"t_outdoor\":", s.t_outdoor);
        addInt(j, ",\"t_outbound\":", s.t_outbound);
        addInt(j, ",\"t_compressor\":", s.t_compressor);
        if (s.inverter) addCount(j, ",\"inverter_power\":", s.inverter_power);
        j += '}';
      }
    }
    addText(j, ",\"big_raw\":", hex(s.big_body, s.big_len).c_str());
  }
  addCount(j, ",\"stats\":{\"rx_frames\":", t.rx_frames);
  addCount(j, ",\"rx_crc_errors\":", t.rx_crc_errors);
  addCount(j, ",\"rx_timeouts\":", t.rx_timeouts);
  addCount(j, ",\"rx_junk_bytes\":", t.rx_junk_bytes);
  addCount(j, ",\"tx_frames\":", t.tx_frames);
  addCount(j, ",\"pings\":", t.pings);
  addCount(j, ",\"poll_ok\":", t.poll_ok);
  addCount(j, ",\"poll_timeouts\":", t.poll_timeouts);
  addCount(j, ",\"cmd_ok\":", t.cmd_ok);
  addCount(j, ",\"cmd_failed\":", t.cmd_failed);
  addCount(j, ",\"bridge_to_ac\":", bridgeBytesToAc());
  addCount(j, ",\"bridge_from_ac\":", bridgeBytesFromAc());
  j += "}}";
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
    else if (v == "turbo") { c.turbo = 1; c.byFan = AK_TURBO; }
    else if (v == "mute" || v == "quiet") { c.mute = 1; c.byFan = AK_MUTE; }
    else { err = F("bad fan"); return false; }
    return true;
  }
  if (key == "swing") {
    // aux.h:3267-3306: keep a fixed vertical position when vertical swing stops, 7 (stop) if it was swinging.
    int8_t keepV = (s.small_valid && s.vlouver != 0) ? s.vlouver : 7;
    const int8_t louver = c.vlouver;  // given before it in the same command
    c.bySwing = true;
    if (v == "off") { c.hswing = 0; c.vlouver = keepV; }
    else if (v == "both") { c.hswing = 1; c.vlouver = 0; }
    else if (v == "vertical") { c.hswing = 0; c.vlouver = 0; }
    else if (v == "horizontal") { c.hswing = 1; c.vlouver = keepV; }
    else { err = F("bad swing"); return false; }
    if (louver >= 0 && louver != c.vlouver) c.lost |= keyBit(AK_VERTICAL_LOUVER);
    return true;
  }
  if (key == "vertical_louver") {
    // One digit: toInt() would read any other text as 0, which is swing.
    if (val.length() != 1 || val[0] < '0' || val[0] > '7' || val[0] == '6') {
      err = F("bad vertical_louver (0..5, 7)");
      return false;
    }
    const int8_t n = val[0] - '0';
    // Given after a swing in the same command, a position is named too, and may turn that vertical swing off.
    if (c.bySwing) {
      c.swKeys |= keyBit(AK_VERTICAL_LOUVER);
      if (!c.vlouver != !n) c.lost |= keyBit(AK_SWING);
    }
    c.vlouver = n;
    return true;
  }
  if (key == "horizontal_swing") return boolField(c.hswing);
  if (key == "turbo") { c.swKeys |= keyBit(AK_TURBO); return boolField(c.turbo); }
  if (key == "mute") { c.swKeys |= keyBit(AK_MUTE); return boolField(c.mute); }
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
  cleanScheduler().userCommand(true, false);  // a raw frame may change power or mode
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
  cleanScheduler().userCommand();  // the frame went out: it counts in every phase of a run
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

// The stored record when its web login is the one in force: the compiled defaults of six crash resets are running (they
// have no login) and the stored settings have one. Empty otherwise: the login of cfg is in force.
static std::unique_ptr<Config> storedLogin() {
  std::unique_ptr<Config> s;
  if (gBootMode != BOOT_SAFE_DEFAULTS) return s;
  s.reset(new Config);
  if (!configReadStored(*s) || !s->web_user[0]) s.reset();
  return s;
}

// The stored settings stay behind their own web login when the compiled defaults (no login) are running.
static bool settingsAuthOk() {
  if (!originOk()) return false;
  const std::unique_ptr<Config> s = storedLogin();
  if (s) {
    if (server.authenticate(s->web_user, s->web_pass)) return true;
    // The third argument is the body of the 401 answer (ESP8266WebServer-impl.h:215-230); the browser shows it
    // when the login prompt is cancelled.
    server.requestAuthentication(BASIC_AUTH, nullptr,
                                 String(F("<!DOCTYPE html><meta charset=\"utf-8\"><title>Login required</title>"
                                          "<p>The stored web login is needed. If it is forgotten, a factory reset "
                                          "erases all settings.</p>" FACTORY_FORM_HTML)));
    return false;
  }
  return authOk();
}

// The addresses in use on the station interface.
static LiveNet liveNet() {
  LiveNet l;
  l.valid = netStaConnected();
  if (!l.valid) return l;
  hal::wifi::addresses(l.ip, l.gateway, l.netmask, l.dns);
  return l;
}

// The description of the settings is given up this long after it began.
static const uint32_t DESCRIBE_MS = 5000;

// One piece of it. false: the client is gone or took too long, and is closed: a browser that stopped reading would make
// each further piece wait for the socket again, and loop() with it.
static bool sendDescriptionPiece(const char *piece, uint32_t since) {
  server.sendContent(piece);
  if (server.client().connected() && millis() - since < DESCRIBE_MS) return true;
  server.client().stop();
  return false;
}

// GET /api/v1/settings: the description the settings page builds its form from, sent chunk by chunk so that the
// document never exists in RAM as a whole.
static void handleSettingsDescription() {
  if (!settingsAuthOk()) return;
  std::unique_ptr<Config> c(new Config);
  settingsRecord(*c);
  const String second = hal::wifi::secondDnsText();
  const uint32_t since = millis();
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, F("application/json"), "");
  if (!sendDescriptionPiece(("{\"groups\":" + settingsDescribeGroups() + ",\"fields\":[").c_str(), since)) return;
  for (size_t i = 0; i < SETTINGS_NFIELDS; i++)
    if (!sendDescriptionPiece(((i ? "," : "") + settingsDescribeField(i)).c_str(), since)) return;
  if (!sendDescriptionPiece(settingsDescribeTail(*c, liveNet(), second.c_str(),
                                                 gBootMode == BOOT_SAFE_DEFAULTS).c_str(), since))
    return;
  server.sendContent("");  // the closing chunk
}

static void sendSaveError(int status, const char *err) {
  server.send(status, F("application/json"), "{\"error\":\"" + jsonEsc(err) + "\"}");
}

// GET and POST /api/cloud: the cloud link's state, and one action on it: the form field "action" and, with the action
// "link" only, "line" (cloud.h, cloudAction). Answered from the not-found handler, so that no handler object is taken
// from the heap. A POST needs the Origin and Host of every request that changes something (settingsAuthOk).
static void handleCloud() {
  if (!settingsAuthOk()) return;
  if (server.method() == HTTP_POST) {
    String action, line;
    bool hasAction = false, hasLine = false;
    for (int i = 0; i < server.args(); i++) {
      const String name = server.argName(i);
      if (name == "plain") continue;  // the body as a whole, which the server adds
      if (name == "action" && !hasAction) {
        action = server.arg(i);
        hasAction = true;
      } else if (name == "line" && !hasLine) {
        line = server.arg(i);
        hasLine = true;
      } else {
        return sendSaveError(400, "unknown field");
      }
    }
    if (!hasAction) return sendSaveError(400, "no action");
    if (hasLine != (action == "link")) return sendSaveError(400, "a link line goes with the action link, and only with it");
    std::string why;
    const int status = cloudAction(action.c_str(), line.c_str(), why);
    if (status != 200) return sendSaveError(status, why.c_str());
  }
  const String document = cloudDocument();
  if (!document.length()) return sendSaveError(503, "not enough free memory");
  server.send(200, F("application/json"), document);
}

// POST /api/config: form fields (the settings page posts the changed ones only), or the JSON object that
// GET /api/config returns. Fields that are not sent stay as they are.
static void saveFromRequest() {
  if (onlineRefuses()) return;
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
  if (vaultHeld()) {
    sendSaveError(409, "the stored settings cannot be read; nothing is saved until a factory reset");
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
      else if ((r.apply & SET_APPLY_UART) && cfg.proto_detected == 1 && protoRegistered(static_cast<ProtoId>(cfg.protocol)) &&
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
// The checks and the flash writes are in upload.cpp; here the request is checked.

static void handleUpdateUpload() {
  hal::http::Upload &u = server.upload();
  // Nothing of upload.cpp is called for this request: its calls would take the download's writer away.
  if (u.status == UPLOAD_FILE_START) uploadBlocked = onlineActive() || restartPending;
  if (uploadBlocked) return;
  if (u.status == UPLOAD_FILE_START) {
    uploadNew();
    // Both before anything is stopped or written.
    if (!originAllowed()) {
      uploadDeny(F("cross-origin request refused"));
      return;
    }
    if (!hostAllowed()) {
      uploadDeny(hostRefusal());
      return;
    }
    const std::unique_ptr<Config> stored = storedLogin();
    const Config &login = stored ? *stored : cfg;
    if (login.web_user[0] && !server.authenticate(login.web_user, login.web_pass)) {
      uploadDeny(F("not authorized"));
      return;
    }
    UploadSource from;
    from.testbuild = server.arg(F("testbuild")) == "1";
    uploadSource(from);
    uploadBegin(hal::http::requestLength(u), server.arg(F("vault")) == "skip");
    // Accepted: a slow link may take longer than a refused or silent sender is given. An upload that uploadBegin
    // refused keeps the short limit: it may not have paused the stall watchdog.
    if (!uploadError().length()) server.msbLongUpload();
  } else if (u.status == UPLOAD_FILE_WRITE) {
    uploadData(u.buf, u.currentSize);
  } else if (u.status == UPLOAD_FILE_END) {
    uploadEnd();
  } else if (u.status == UPLOAD_FILE_ABORTED) {
    uploadAbort();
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
  // A second POST behind a good upload would find nothing staged and give up the first one's install.
  if (restartPending) {
    uploadBlocked = false;
    sendResult(409, false, "error", F("the dongle is about to restart into the installed update"));
    return;
  }
  if (uploadBlocked || onlineActive()) {
    uploadBlocked = false;
    sendResult(409, false, "error", F("an online update is running"));
    return;
  }
  if (!originAllowed()) {
    sendResult(403, false, "error", F("cross-origin request refused"));
    return;
  }
  if (!hostAllowed()) {
    sendResult(403, false, "error", hostRefusal());
    return;
  }
  const std::unique_ptr<Config> stored = storedLogin();
  const Config &login = stored ? *stored : cfg;
  if (login.web_user[0] && !server.authenticate(login.web_user, login.web_pass)) {
    server.requestAuthentication();
    return;
  }
  const bool staged = uploadTake();
  if (uploadError().length() || !staged) {
    String e = uploadError().length() ? uploadError() : String(F("no file received"));
    discardUpdate();
    if (flashWriteActive()) e += F("; the dongle restarts to restore normal operation");
    sendResult(500, false, "error", e);
    // The UART engine was stopped for the write; a reboot restores everything cleanly.
    if (flashWriteActive()) scheduleReboot(2000);
    return;
  }
  restartPending = true;
  if (uploadNote()) {
    sendResult(200, true, "detail", uploadNote());
    scheduleReboot(1500);
    return;
  }
  sendResult(200, true, "", String());
  scheduleReboot(1500);
}

// ---------------------------------------------------------------- online update
static void answerOnline(int status, const char *why) {
  if (status == 200) sendResult(200, true, "", String());
  else sendResult(status, false, "error", why);
}

// The requests of the online update and of the signature switch: a Host that names the dongle, then the login, if one is
// set. False after answering.
static bool onlineRequestOk() {
  if (!hostAllowed()) {
    sendResult(403, false, "error", hostRefusal());
    return false;
  }
  return settingsAuthOk();
}

static void handleOnlineCheck() {
  if (!onlineRequestOk()) return;
  const char *why = nullptr;
  const int status = onlineCheck(why);
  answerOnline(status, why);
}

static void handleOnlineInstall() {
  if (!onlineRequestOk()) return;
  const char *why = nullptr;
  const int status = onlineInstall(server.arg(F("version")).c_str(), why);
  answerOnline(status, why);
}

static void handleOnlineOptions() {
  if (!onlineRequestOk()) return;
  int daily = -1, offerPre = -1;
  if (server.hasArg(F("daily"))) daily = parseBool(server.arg(F("daily")));
  if (server.hasArg(F("prerelease"))) offerPre = parseBool(server.arg(F("prerelease")));
  if ((server.hasArg(F("daily")) && daily < 0) || (server.hasArg(F("prerelease")) && offerPre < 0)) {
    answerOnline(400, "daily and prerelease take 0 or 1");
    return;
  }
  const char *why = nullptr;
  const int status = onlineOptions(daily, offerPre, why);
  answerOnline(status, why);
}

// "Require signed firmware" (signing.h). Switching it off takes a power-on between the request and its confirmation.
static void handleOnlineSigningStep(int (*step)(const char *&)) {
  if (!onlineRequestOk() || onlineRefuses()) return;
  const char *why = nullptr;
  const int status = step(why);
  answerOnline(status, why);
}
static void handleOnlineSigningOff() { handleOnlineSigningStep(signingRequestOff); }
static void handleOnlineSigningConfirm() { handleOnlineSigningStep(signingConfirmOff); }
static void handleOnlineSigningOn() {
  if (!onlineRequestOk() || onlineRefuses()) return;
  const char *why = nullptr;
  const int status = signingRequireOn(why);
  answerOnline(status, why);
}

// ---------------------------------------------------------------- maintenance
static void handleReboot() {
  if (!authOk()) return;
  if (onlineRefuses()) return;
  sendResult(200, true, "detail", F("restarting"));
  scheduleReboot(1000);
}

static void handleSafeMode() {
  if (!authOk()) return;
  if (onlineRefuses()) return;
  safeModeForceNext();
  sendResult(200, true, "detail", F("restarting into safe mode"));
  scheduleReboot(1000);
}

static void handleFactory() {
  if (!authOk()) return;
  if (onlineRefuses()) return;
  discardUpdate();  // before any erase: eboot must hold no command for an image the reset could write into
  cloudStop();      // nothing of the link is written back after the erase
  const bool done = factoryReset();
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
  hal::http::collectOriginHeaders(server);  // for originAllowed()
  hal::http::onRequest<diagNoteHttp>(server);  // time of the last request, kept in the run record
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
  server.on("/update/check", HTTP_POST, handleOnlineCheck);
  server.on("/update/online", HTTP_POST, handleOnlineInstall);
  server.on("/update/options", HTTP_POST, handleOnlineOptions);
  server.on("/update/signing/off", HTTP_POST, handleOnlineSigningOff);
  server.on("/update/signing/confirm", HTTP_POST, handleOnlineSigningConfirm);
  server.on("/update/signing/on", HTTP_POST, handleOnlineSigningOn);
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
    if (onlineRefuses()) return;
    server.send(200, F("application/json"), F("{\"reboot\":true}"));
    scheduleReboot(1000);
  });
  server.onNotFound([]() {
    if (server.uri() == "/api/cloud" && (server.method() == HTTP_GET || server.method() == HTTP_POST)) return handleCloud();
    server.send(404, F("text/plain"), F("not found"));
  });
  server.begin();
}

// One request while an online check or install runs (busyweb.h).
template <class Client> static void answerBusy(Client &client) {
  static const char PAGE[] PROGMEM = "/update", SCRIPT[] PROGMEM = "/update.js", COMMON[] PROGMEM = "/common.js",
                    STYLE[] PROGMEM = "/app.css";
  static const busyweb::Page PAGES[] = {
      {PAGE, WEB_update_html_TYPE, WEB_update_html, sizeof(WEB_update_html)},
      {SCRIPT, WEB_update_js_TYPE, WEB_update_js, sizeof(WEB_update_js)},
      {COMMON, WEB_common_js_TYPE, WEB_common_js, sizeof(WEB_common_js)},
      {STYLE, WEB_app_css_TYPE, WEB_app_css, sizeof(WEB_app_css)}};
  const busyweb::Device device = {cfg.hostname, apiBuildId(), hal::sys::sketchSize(), hal::sys::flashChipSize(),
                                  cfg.web_user, cfg.web_pass};
  diagNoteHttp();
  busyweb::answer(client, device, PAGES, sizeof(PAGES) / sizeof(PAGES[0]));
}

// A functor, so that answerBusy() is made only where the platform hands a connection over.
struct BusyAnswer {
  template <class Client> void operator()(Client &client) const { answerBusy(client); }
};

void webLoop() {
  if (hal::http::serveBusy(server, onlineBusy(), BusyAnswer())) return;
  server.handleClient();
}
