// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of what of src/hal/ambz2/ talks to the chip: safemode.cpp and retain_inl.h on the boot-state sector,
// diag.cpp's watchdog, wifi.cpp with its wrappers for open networks and the requests http_inl.h refuses. The chip and
// the libraries are the stand-ins of stub_ambz2/. Build and run: sh test/native/run.sh
#include <lwip/dns.h>
#include <timers.h>
#include "diag.h"
#include "safemode.h"
#include "hal/http.h"
#include "hal/retain.h"
#include "hal/store.h"
#include "hal/wifi.h"

uint32_t fake_ms = 1000;
EspStub ESP;
FakeLt fakeLt;

static int fails = 0, checks = 0;
static void expect(bool ok, const char *what) { checks++; if (!ok) { fails++; printf("FAIL: %s\n", what); } }

// ------------------------------------------------------------------ the SDK calls behind the wrappers
struct SdkCall {
  int count = 0;
  rtw_security_t type = RTW_SECURITY_OPEN;
  std::string ssid, pass;
  bool passNull = false;
  int passLen = -1;
  void note(const char *s, rtw_security_t t, const char *p, int len) {
    count++;
    ssid = s;
    type = t;
    passNull = !p;
    pass = p ? p : "";
    passLen = len;
  }
  bool open() const { return type == RTW_SECURITY_OPEN && !passNull && pass.empty() && passLen == 0; }
  bool wpa2(const std::string &p) const {
    return type == RTW_SECURITY_WPA2_AES_PSK && pass == p && passLen == static_cast<int>(p.size());
  }
};
static SdkCall connectCall, apCall;

extern "C" {
int __real_wifi_connect(char *ssid, rtw_security_t type, char *password, int, int password_len, int, void *) {
  connectCall.note(ssid, type, password, password_len);
  return 0;
}
int __real_wifi_start_ap(char *ssid, rtw_security_t type, char *password, int, int password_len, int) {
  apCall.note(ssid, type, password, password_len);
  return 0;
}
}

// ------------------------------------------------------------------ boot state
static void boot(lt_reboot_reason_t reason, BootMode want, uint32_t crashes, const char *what) {
  fakeChip.reason = reason;
  const BootMode mode = safeModeBegin();
  expect(mode == want && safeModeCrashCount() == crashes, what);
}

static void testSafeMode() {
  memset(fakeLt.mem, 0xFF, sizeof(fakeLt.mem));
  boot(REBOOT_REASON_POWER, BOOT_NORMAL, 0, "power-on with an erased sector");
  expect(fakeLt.erases == 0 && fakeLt.writes == 0, "which writes nothing");
  boot(REBOOT_REASON_WATCHDOG, BOOT_NORMAL, 1, "a watchdog reset counts");
  expect(fakeLt.erases == 1 && fakeLt.writes == 1, "one write for it");
  boot(REBOOT_REASON_UNKNOWN, BOOT_NORMAL, 2, "a reset of unknown kind counts");
  boot(REBOOT_REASON_SOFTWARE, BOOT_SAFE, 3, "an unannounced software reset counts: safe mode");

  ambz2boot::restartDeliberately();
  expect(fakeChip.reboots == 1, "an announced restart restarts");
  boot(REBOOT_REASON_SOFTWARE, BOOT_SAFE, 3, "and is not counted");

  safeModeMarkCrash();  // nothing announced: no write
  const int writes = fakeLt.writes;
  ambz2boot::record().flags |= ambz2boot::DELIBERATE;
  ambz2boot::save();
  safeModeMarkCrash();
  expect(fakeLt.writes == writes + 2, "marking a crash withdraws the announcement");
  boot(REBOOT_REASON_SOFTWARE, BOOT_SAFE, 4, "so the restart counts");

  fake_ms = 59000;
  safeModeLoop();
  expect(safeModeCrashCount() == 4, "the count stands for 60 s");
  fake_ms = 61000;
  const int before = fakeLt.writes;
  safeModeLoop();
  safeModeLoop();
  expect(safeModeCrashCount() == 0 && fakeLt.writes == before + 1, "then is cleared with one write");

  safeModeForceNext();
  ambz2boot::restartDeliberately();
  boot(REBOOT_REASON_SOFTWARE, BOOT_SAFE, 0, "forced safe mode");

  fakeLt.readFails = true;
  boot(REBOOT_REASON_SOFTWARE, BOOT_NORMAL, 1, "an unreadable sector starts over");
  fakeLt.readFails = false;

  static const struct { lt_reboot_reason_t reason; const char *text; } TEXT[] = {
      {REBOOT_REASON_POWER, "power on"}, {REBOOT_REASON_SOFTWARE, "software restart"},
      {REBOOT_REASON_WATCHDOG, "hardware watchdog"}, {REBOOT_REASON_DEBUGGER, "debugger"},
      {REBOOT_REASON_UNKNOWN, "unknown"}};
  for (const auto &t : TEXT) {
    fakeChip.reason = t.reason;
    expect(!strcmp(resetReasonText(), t.text), t.text);
  }
}

static void testRetain() {
  memset(fakeLt.mem, 0xFF, sizeof(fakeLt.mem));
  boot(REBOOT_REASON_POWER, BOOT_NORMAL, 0, "fresh");
  CleanRecord record{};
  record.ok_day = 77;
  CleanRun run{};
  run.night = 78;
  hal::retain::writeCleanRecord(record);
  hal::retain::writeCleanRun(run);
  ambz2boot::restartDeliberately();
  boot(REBOOT_REASON_SOFTWARE, BOOT_NORMAL, 0, "restart");
  CleanRecord r2{};
  CleanRun u2{};
  expect(hal::retain::readCleanRecord(r2) && r2.ok_day == 77 && hal::retain::readCleanRun(u2) && u2.night == 78,
         "the self clean records come back after a restart");
  boot(REBOOT_REASON_POWER, BOOT_NORMAL, 0, "power-on");
  expect(hal::retain::readCleanRecord(r2) && r2.ok_day == 0 && hal::retain::readCleanRun(u2) && u2.night == 0,
         "and not after power-on");
}

// ------------------------------------------------------------------ watchdog
static int feedsNow() {
  const int before = fakeChip.watchdogFeeds;
  fakeTimer.callback(nullptr);
  return fakeChip.watchdogFeeds - before;
}

static void testWatchdog() {
  fake_ms = 1000;
  fakeTimer.createFails = true;
  diagBegin();
  expect(fakeChip.watchdogMs == 0, "no timer: the watchdog stays off");
  fakeTimer.createFails = false;
  fakeTimer.startFails = true;
  diagBegin();
  expect(fakeChip.watchdogMs == 0, "a timer that does not start: off");
  fakeTimer.startFails = false;
  diagBegin();
  expect(fakeChip.watchdogMs == 20000 && fakeTimer.started && fakeTimer.repeats && fakeTimer.period == 1000,
         "20 s watchdog, fed by a 1 s timer");
  fake_ms += 119999;
  expect(feedsNow() == 1, "fed while loop() is less than 120 s behind");
  fake_ms += 1;
  expect(feedsNow() == 0, "not fed after a stall");
  diagPause(true);
  fake_ms += 500000;
  expect(feedsNow() == 1, "fed while the check is paused");
  diagPause(false);
  expect(feedsNow() == 1, "the pause ends with a fresh start");
  fake_ms += 120000;
  diagLoop();
  expect(feedsNow() == 1 && fakeChip.delayed == 1, "a loop pass is progress and sleeps one tick");
  diagNoteDisconnect(1);
  diagNoteDisconnect(2);
  expect(diagDisconnects() == 2 && diagPrevJson().s == "{\"valid\":false,\"disconnects_now\":2}", "disconnects");
}

// ------------------------------------------------------------------ open and protected networks
static void testWifi() {
  using namespace hal::wifi;
  join("open net", "");
  expect(connectCall.count == 1 && connectCall.ssid == "open net" && connectCall.open(), "an open network is joined open");
  WiFi.restore();
  expect(connectCall.count == 2 && connectCall.open(), "and stays open over a mode change");
  join("open net", nullptr);
  expect(connectCall.count == 3 && connectCall.open(), "a null password is open too");
  join("home", "password1");
  expect(connectCall.count == 4 && connectCall.wpa2("password1"), "a password is passed on unchanged");
  WiFi.restore();
  expect(connectCall.wpa2("password1"), "also over a mode change");
  join("home", "short");
  expect(connectCall.count == 5, "a password under 8 characters joins nothing");

  expect(apStart("hotspot") && apCall.count == 1 && apCall.ssid == "hotspot" && apCall.open(), "an open hotspot");
  WiFi.restore();
  expect(apCall.count == 2 && apCall.open(), "which stays open over a mode change");
  expect(apStart("hotspot", "minisplitbuddy") && apCall.wpa2("minisplitbuddy"), "a protected hotspot");
  join("open net", "");
  WiFi.restore();
  expect(apCall.wpa2("minisplitbuddy") && connectCall.open(), "the two are told apart");
  expect(WiFi.nullLengths == 0, "LibreTiny never sees a null password");

  // A password equal to the mark, entered for a network that has one, is sent as it is.
  join("home", "\x01open\x02\x03\x04");
  expect(connectCall.wpa2("\x01open\x02\x03\x04"), "the mark counts only for a network asked for as open");
  expect(!apStart("") && apClients() == 2, "no hotspot without a name");
  apStop();
  expect(apClients() == 0, "no clients without a hotspot");
  expect(secondDnsText().length() == 0, "no second DNS server");
  fakeSecondDns.addr = 1;
  expect(secondDnsText() == "9.9.9.9", "a second DNS server");
}

// ------------------------------------------------------------------ requests this image refuses
static int noted = 0;
static void note() { noted++; }

static void testHttp() {
  WebServer server;
  hal::http::onRequest<note>(server);
  expect(server.handlers.size() == 2, "two handlers before the routes");
  if (server.handlers.size() != 2) return;
  RequestHandler &noter = *server.handlers[0], &refuser = *server.handlers[1];
  expect(!noter.canHandle(HTTP_POST, "/update") && noted == 1, "the first only notes the request");
  for (const char *uri : {"/update", "/api/detect"}) {
    server.status = 0;
    expect(refuser.canHandle(HTTP_POST, uri) && !refuser.canUpload(uri) && refuser.handle(server, HTTP_POST, uri) &&
               server.status == 404,
           uri);
  }
  for (const char *uri : {"/", "/update", "/api/config", "/api/state", "/reboot", "/api/detect"}) {
    server.status = 0;
    expect(!refuser.canHandle(HTTP_GET, uri) && !refuser.handle(server, HTTP_GET, uri) && server.status == 0, uri);
  }
  for (const char *uri : {"/api/config", "/api/cmd", "/factory", "/reboot", "/safemode", "/api/reboot"})
    expect(!refuser.canHandle(HTTP_POST, uri), uri);
}

int main() {
  testSafeMode();
  testRetain();
  testWatchdog();
  testWifi();
  testHttp();
  printf("ambz2 chip side: %d checks, %d failures\n", checks, fails);
  return fails ? 1 : 0;
}
