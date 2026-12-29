// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side dump of every document the web server gives, for state_compare.sh: it builds this file with the sources of
// one revision (web.cpp, apiv1.cpp, settings.cpp, config.cpp and what they format with) and calls the handlers that
// webBegin() registers, with fixed time, random numbers and module values. Printed: each request with the status, the
// headers, the chunks and the body of the answer, and what an event stream client receives. Only interfaces that the
// compared revisions share are used here.
#include <Arduino.h>
#include <ESP8266WebServer.h>
#include <ESP8266WiFi.h>
#include <cstdarg>
#include <time.h>
#include "acaux.h"
#include "acuart.h"
#include "apiv1.h"
#include "boot.h"
#include "bridge.h"
#include "cleansched.h"
#include "config.h"
#include "diag.h"
#include "mqtt.h"
#include "netmgr.h"
#include "protodetect.h"
#include "proto/registry.h"
#include "safemode.h"
#include "settings.h"
#include "tzrule.h"
#include "upload.h"
#include "web.h"

uint32_t fake_ms = 100000;
EspStub ESP;
WiFiStub WiFi;
static time_t fake_time = 1798675200;  // 2026-12-31 00:00:00 UTC
extern "C" time_t time(time_t *out) {
  if (out) *out = fake_time;
  return fake_time;
}

// ---- What the two files read from the rest of the firmware; the values and the variants are set below.
static AcState state;
static AcStats stats;
static bool detecting, paused, mqttUp, staUp, flashing, commandsFail, linkUp = true, uartOpen = true;
static const char *uartError = "";
static AuxLogEntry logEntry;
const AcState &auxState() { return state; }
const AcState &auxPendingState() { return state; }
const AcStats &auxStats() { return stats; }
uint32_t auxLastPingMs() { return 1; }
bool auxQueueCommand(const AcCommand &, String &err) {
  if (commandsFail) err = "queue refused";
  return !commandsFail;
}
bool auxSendRaw(const uint8_t *, uint8_t, uint8_t) { return !commandsFail; }
size_t auxLogCount() { return 1; }
const AuxLogEntry &auxLogAt(size_t) { return logEntry; }
const char *modeName(uint8_t) { return "fan_only"; }
const char *fanName(uint8_t) { return "medium"; }
uint32_t safeModeCrashCount() { return 6; }
void safeModeForceNext() {}
const char *resetReasonText() { return "Software/System restart"; }
String diagPrevJson() { return String("{}"); }
String diagPrevText() { return String("none"); }
uint32_t diagDisconnects() { return 3; }
void diagNoteHttp() {}
bool netStaConnected() { return staUp; }
String netStatusText() { return String("connected"); }
bool mqttConnected() { return mqttUp; }
void mqttPublishStateSoon() {}
void mqttBegin() {}
bool acUartActive() { return uartOpen; }
bool acUartCanSend() { return uartOpen; }
String acUartDescribe() { return String("HW UART0 TX1 RX3 4800 8E1"); }
const char *acUartError() { return uartError; }
String detectStatus() { return String("status of the detection"); }
bool detectRunning() { return detecting; }
void detectStart(bool) {}
bool bridgeEnginePaused() { return paused; }
String bridgeClientIp() { return String("192.0.2.77"); }
uint32_t bridgeBytesToAc() { return 1; }
uint32_t bridgeBytesFromAc() { return 2; }
uint32_t bridgeBytesDropped() { return 3; }
void scheduleReboot(uint32_t ms) { printf("reboot in %u\n", static_cast<unsigned>(ms)); }
void applySettings(uint8_t changed) { printf("apply %u\n", changed); }
bool flashWriteActive() { return flashing; }
bool factoryReset() { return !commandsFail; }
void discardUpdate() {}
uint32_t updateRoom() { return 500000; }
static String noError;
void uploadNew() {}
void uploadDeny(const String &) {}
void uploadBegin(uint32_t, bool) {}
void uploadData(uint8_t *, size_t) {}
void uploadEnd() {}
void uploadAbort() {}
const String &uploadError() { return noError; }
bool uploadTake() { return !commandsFail; }

// A module with every capability, whose values the variants change.
struct Module : AcProtocol {
  ProtoId pid = PROTO_AUX;
  ClimateState st{};
  uint32_t capBits = 0xFFFFFFFFu;
  ProtoId id() const override { return pid; }
  const char *name() const override { return pid == PROTO_AUX ? "AUX" : "Haier"; }
  LineSettings line() const override { return LineSettings{4800, 8, 'E', 1}; }
  void begin() override {}
  void end() override {}
  void loop() override {}
  bool linkUp() const override { return ::linkUp; }
  bool busy() const override { return false; }
  void numbered(uint16_t) override {}
  uint16_t unfinished() const override { return 0; }
  uint32_t failedKeys() const override { return commandsFail ? 3u : 0u; }
  const ClimateState &state() const override { return st; }
  uint32_t caps() const override { return capBits; }
  void targetRange(ClMode, float &lo, float &hi) const override { lo = 16; hi = 32; }
  bool apply(const ClimateCommand &, String &err) override {
    if (commandsFail) err = "refused";
    return !commandsFail;
  }
  void extrasJson(String &out) const override { out = "{\"health\":true,\"vertical_louver\":2}"; }
  bool applyExtra(const String &, const String &, String &err) override {
    if (commandsFail) err = "extra refused";
    return !commandsFail;
  }
  size_t probe(uint8_t *, size_t) const override { return 0; }
  bool frameSeen() const override { return false; }
  void setListenOnly(bool) override {}
  void setPaused(bool) override {}
  uint32_t trafficCount() const override { return 0; }
};
static Module module;
static AcProtocol *active = &module;
AcProtocol *protoActive() { return active; }
AcProtocol *protoById(ProtoId id) { return id == PROTO_NONE ? nullptr : &module; }
uint32_t protoDroppedKeys(uint32_t *replaced) {
  if (replaced) *replaced = 0;
  return 0;
}

typedef std::map<std::string, std::string> Map;

static void request(const char *path, HTTPMethod method, const Map &args = Map(), const Map &headers = Map()) {
  ESP8266WebServer &s = *ESP8266WebServer::last;
  s.requestMethod = method;
  s.args.clear();
  s.args.insert(args.begin(), args.end());
  s.headers = headers;
  s.status = 0;
  s.body.clear();
  s.sent.clear();
  printf("%s %s", method == HTTP_GET ? "GET" : "POST", path);
  for (const auto &a : args) printf(" %s=%s", a.first.c_str(), a.second.c_str());
  for (const auto &h : headers) printf(" [%s: %s]", h.first.c_str(), h.second.c_str());
  puts("");
  auto it = s.routes.find({path, method});
  if (it == s.routes.end()) s.notFound();
  else it->second.handler();
  printf("-> %d\n%s%s\n", s.status, s.sent.c_str(), s.body.c_str());
}

static void documents() {
  for (const char *path : {"/api/v1/info", "/api/v1/state", "/api/v1/capabilities", "/api/state", "/api/config",
                           "/api/v1/settings", "/api/log", "/nothing"})
    request(path, HTTP_GET);
}

// The stored record and the running one, as a freshly set up dongle has them.
static Config start() {
  Config c;
  configDefaults(c);
  strcpy(c.wifi_ssid, "net");
  strcpy(c.hostname, "dongle");
  return c;
}

static void save(const Map &args) {
  cfg = start();
  configWrite(cfg);
  request("/api/config", HTTP_POST, args);
}

// The older side of a comparison may have a ClimateState without errorKnown.
template <class S> static auto setErrorKnown(S &st, int) -> decltype(st.errorKnown = true, void()) { st.errorKnown = true; }
template <class S> static void setErrorKnown(S &, long) {}

int main() {
  setenv("TZ", "UTC0", 1);
  tzset();
  memset(&state, 0, sizeof(state));
  memset(&stats, 0x5A, sizeof(stats));
  logEntry.ms = 5;
  logEntry.dir = '<';
  logEntry.len = 3;
  logEntry.data[0] = 0xBB;
  module.st.mode = CL_COOL;
  module.st.target = 21.5f;
  module.st.room = 19.0f;
  module.st.outdoor = -4.0f;
  fakeFlash.sketchSize = 500000;
  cfg = start();
  configWrite(cfg);
  webBegin();

  // Every state document in 64 configurations.
  for (int v = 0; v < 64; v++) {
    printf("== variant %d\n", v);
    active = v & 1 ? nullptr : &module;
    module.pid = v & 2 ? PROTO_AUX : PROTO_HAIER;
    state.small_valid = state.big_valid = v & 4;
    state.power = state.turbo = state.health = state.defrost = v & 8;
    state.setpoint = 23.5f;
    state.ambient = -3.25f;
    state.t_outdoor = -7;
    state.vlouver = 3;
    state.big_len = 8;
    module.st.valid = v & 16;
    module.st.error = v & 8 ? 3 : 0;
    setErrorKnown(module.st, 0);  // a revision without the flag serves the code as it is
    state.big_ms = fake_ms;
    gBootMode = v & 32 ? BOOT_SAFE : BOOT_NORMAL;
    detecting = v % 7 == 0;
    paused = v % 11 == 0;
    mqttUp = staUp = v & 8;
    linkUp = v % 13 != 0;
    fake_ms += 1000;
    apiLoop();
    documents();
  }

  // Settings documents and saves: every UART wiring with every LED and button pin, and the software serial pins.
  gBootMode = BOOT_NORMAL;
  active = &module;
  detecting = paused = false;
  linkUp = staUp = true;
  puts("== settings");
  const int pins[] = {-1, 0, 1, 2, 3, 5, 6, 13, 15, 16, 17};
  for (int mode = 0; mode <= 4; mode++)
    for (int led : pins)
      for (int button : pins)
        save({{"uart_mode", std::to_string(mode)}, {"led_pin", std::to_string(led)},
              {"button_pin", std::to_string(button)}});
  for (int rx : pins)
    for (int tx : pins)
      save({{"uart_mode", "3"}, {"rx_pin", std::to_string(rx)}, {"tx_pin", std::to_string(tx)}, {"led_pin", "-1"}});
  // Stored pins that the wiring takes over: named in the state and settings documents.
  for (int mode = 0; mode <= 4; mode++)
    for (int led : pins)
      for (int button : {-1, 1, 3, 15}) {
        cfg = start();
        cfg.uart_mode = mode;
        cfg.led_pin = led;
        cfg.button_pin = button;
        configWrite(cfg);
        printf("== stored %d %d %d\n", mode, led, button);
        request("/api/config", HTTP_GET);
        request("/api/v1/settings", HTTP_GET);
        request("/api/state", HTTP_GET);
      }
  // A save of each field on its own, with values that are taken and values that are refused.
  for (size_t i = 0; i < SETTINGS_NFIELDS; i++)
    for (const char *value : {"", "0", "1", "3", "7", "80", "1234", "99999999", "x", "a b", "192.0.2.9", "bad#name"})
      save({{SETTINGS_FIELDS[i].name, value}});
  save({{"static_ip", "1"}});
  save({{"plain", "{\"hostname\":\"renamed\",\"uart_mode\":1}"}});
  save({{"plain", "{broken"}});
  save({{"nothing", "1"}});

  // Commands, the other POSTs, login and origin.
  puts("== commands");
  cfg = start();
  configWrite(cfg);
  for (int fail = 0; fail < 2; fail++) {
    commandsFail = fail;
    for (int pid = 0; pid < 2; pid++) {
      module.pid = pid ? PROTO_AUX : PROTO_HAIER;
      request("/api/v1/command", HTTP_POST, {{"plain", "{\"mode\":\"heat\",\"target\":22,\"health\":true}"}});
      request("/api/v1/command", HTTP_POST, {{"plain", "{broken"}});
      request("/api/v1/command", HTTP_POST, {{"mode", "off"}, {"fan", "low"}});
      request("/api/v1/command", HTTP_POST, {{"mode", "warm"}});
      request("/api/cmd", HTTP_POST, {{"swing", "both"}, {"vertical_louver", "2"}});
      request("/api/cmd", HTTP_POST, {{"mode", "cool"}});
      request("/api/cmd", HTTP_POST, {{"nothing", "1"}});
      request("/api/cmd", HTTP_POST);
      request("/api/raw", HTTP_POST, {{"type", "06"}, {"body", "11 01"}});
      request("/api/raw", HTTP_POST, {{"type", "zz"}, {"body", "11"}});
      apiLoop();
      request("/api/v1/state", HTTP_GET);
      request("/api/v1/info", HTTP_GET);
    }
    request("/api/detect", HTTP_POST);
    request("/api/reboot", HTTP_POST);
    request("/reboot", HTTP_POST);
    request("/safemode", HTTP_POST);
    request("/factory", HTTP_POST);
    request("/factory", HTTP_POST, {{"page", "1"}});
    request("/update", HTTP_POST);
  }
  commandsFail = false;
  request("/api/detect", HTTP_POST, Map(), {{"Origin", "http://other"}, {"Host", "dongle"}});
  cfg = start();
  strcpy(cfg.web_user, "u");
  strcpy(cfg.web_pass, "p");
  configWrite(cfg);
  ESP8266WebServer::last->loginOk = false;
  documents();
  gBootMode = BOOT_SAFE_DEFAULTS;
  documents();
  ESP8266WebServer::last->loginOk = true;
  documents();

  // The event stream: the response header, the events of changing states and the keep-alive.
  puts("== events");
  gBootMode = BOOT_NORMAL;
  cfg = start();
  module.pid = PROTO_HAIER;
  TcpPeer peer;
  ESP8266WebServer::last->connection.peer = &peer;
  request("/api/v1/events", HTTP_GET);
  for (int i = 0; i < 400; i++) {
    fake_ms += 100;
    if (i % 50 == 0) {
      module.st.valid = true;
      module.st.target = 17.0f + i / 50;
    }
    apiLoop();
  }
  for (int i = 0; i < 400; i++) {  // unchanged: longer than the keep-alive period
    fake_ms += 100;
    apiLoop();
  }
  fwrite(peer.fromDongle.data(), 1, peer.fromDongle.size(), stdout);
  apiStop();
  printf("\nstream open after apiStop: %d\n", peer.open);
  return 0;
}
