// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of what of src/hal/ambz2/ talks to the chip: safemode.cpp and retain_inl.h on the boot-state sector,
// diag.cpp's watchdog, wifi.cpp with its wrappers for open networks and the request hook of http_inl.h. The chip and
// the libraries are the stand-ins of stub_ambz2/. Build and run: sh test/native/run.sh
#include <lwip/dns.h>
#include <timers.h>
#include "diag.h"
#include "boot_guard.h"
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
  fakeChip.watchdogMs = 20000;  // as the boot guard leaves it
  fakeTimer.createFails = true;
  diagBegin();
  expect(fakeChip.watchdogMs == 0, "no timer: the watchdog is switched off");
  fakeTimer.createFails = false;
  fakeTimer.startFails = true;
  fakeChip.watchdogMs = 20000;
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
  diagPause(true);
  fake_ms += 599999;
  diagPause(true);
  expect(feedsNow() == 1, "a pause feeds for 10 minutes");
  fake_ms += 1;
  expect(feedsNow() == 0, "and no longer, also when it is asked for again");
  diagPause(false);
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

// ------------------------------------------------------------------ the request hook
static int noted = 0;
static void note() { noted++; }

static void testHttp() {
  hal::http::Server server;
  hal::http::onRequest<note>(server);
  expect(server.handlers.size() == 1, "one handler before the routes");
  if (server.handlers.size() != 1) return;
  RequestHandler &noter = *server.handlers[0];
  expect(!noter.canHandle(HTTP_POST, "/update") && noted == 1, "it notes the request and takes none");
  expect(!noter.canHandle(HTTP_GET, "/") && !noter.canHandle(HTTP_POST, "/api/detect") && noted == 3, "every one");
  expect(!diagHttpSeen(), "no request reported yet");
  diagNoteHttp();
  expect(diagHttpSeen(), "a request reached the server");
}

// ------------------------------------------------------------------ replies go out in waiting pieces
using Server = hal::http::Server;

static std::string textOf(size_t n) {
  std::string s(n, ' ');
  for (size_t i = 0; i < n; i++) s[i] = char('a' + i % 26);
  return s;
}
static bool pieces(const StubClient &c) {
  for (size_t n : c.asked)
    if (!n || n > 1024) return false;
  return !c.asked.empty();
}
static bool endsWith(const std::string &s, const std::string &tail) {
  return s.size() >= tail.size() && !s.compare(s.size() - tail.size(), tail.size(), tail);
}
// The body of a chunked reply, "?" if the framing is broken.
static std::string dechunk(const std::string &reply) {
  size_t at = reply.find("\r\n\r\n");
  if (at == std::string::npos) return "?";
  at += 4;
  std::string body;
  for (;;) {
    const size_t line = reply.find("\r\n", at);
    if (line == std::string::npos) return "?";
    const size_t n = strtoul(reply.substr(at, line - at).c_str(), nullptr, 16);
    at = line + 2;
    if (reply.size() < at + n + 2 || reply.compare(at + n, 2, "\r\n")) return "?";
    if (!n) return at + 2 == reply.size() ? body : "?";
    body += reply.substr(at, n);
    at += n + 2;
  }
}

static void testReplies() {
  const std::string large = textOf(9661);  // the size of app.js that image-1 never got out (measured 2026-12-28)
  fake_ms = 1000;
  {
    Server s;
    s.request = [&] { s.send(200, "application/json", String(large.c_str())); };
    s.handleClient();
    StubClient &c = s.client();
    expect(pieces(c) && c.asked.size() == 11 && endsWith(c.data, "\r\n\r\n" + large) && !c.stops,
           "a large text reply: header and 10 pieces of at most 1024 bytes");
  }
  {
    Server s;
    s.request = [&] {
      hal::http::sendFlashBody(s, 200, "text/css", reinterpret_cast<const uint8_t *>(large.data()), large.size());
    };
    s.handleClient();
    expect(pieces(s.client()) && endsWith(s.client().data, "\r\n\r\n" + large), "a file from flash");
  }
  {
    Server s;
    s.client().perWrite = 100;
    s.request = [&] { s.send(200, "text/plain", String(large.c_str())); };
    const int waits = fakeChip.delayed, feeds = fakeChip.watchdogFeeds;
    s.handleClient();
    expect(endsWith(s.client().data, "\r\n\r\n" + large) && !s.client().stops, "partial writes: it continues");
    expect(fakeChip.delayed > waits && fakeChip.watchdogFeeds > feeds, "after a wait, with the watchdog fed");
  }
  {
    Server s;
    s.client().stalls = 50;
    s.client().writeMs = 20;
    s.request = [&] { s.send(200, "text/plain", String(large.c_str())); };
    s.handleClient();
    expect(endsWith(s.client().data, "\r\n\r\n" + large) && !s.client().stops, "a stall, then recovery");
  }
  {
    Server s;
    s.client().stalls = 1000000;
    s.client().writeMs = 1000;
    s.request = [&] {
      s.send(200, "text/plain", String(large.c_str()));
      s.send(200, "text/plain", "more");
    };
    const uint32_t from = fake_ms;
    s.handleClient();
    expect(fake_ms - from == 30000 && s.client().stops && s.client().data.empty(),
           "given up at the deadline, the connection closed, nothing after it");
    // The next request has its own time.
    s.client() = StubClient();
    s.client().writeMs = 20000;
    s.request = [&] { s.send(200, "text/plain", "ok"); };
    s.handleClient();
    expect(endsWith(s.client().data, "\r\n\r\nok") && !s.client().stops, "the deadline counts per reply");
  }
  {
    Server s;
    s.client().writeMs = 4000;  // takes each piece, too slowly for the whole reply
    s.request = [&] { s.send(200, "text/plain", String(large.c_str())); };
    s.handleClient();
    expect(s.client().asked.size() == 8 && s.client().stops, "a trickle ends at the deadline too");
  }
  {
    Server s;
    s.client().goneAt = 2048;
    s.request = [&] { s.send(200, "text/plain", String(large.c_str())); };
    const uint32_t from = fake_ms;
    s.handleClient();
    expect(s.client().data.size() == 2048 && fake_ms == from && s.client().asked.size() == 3,
           "a client that is gone ends the sending at once");
  }
  {
    Server s;
    s.client().perWrite = 1;  // splits the chunk framing too
    s.request = [&] {
      s.setContentLength(CONTENT_LENGTH_UNKNOWN);
      s.send(200, "application/json", "");
      s.sendContent("{\"fields\":[");
      s.sendContent(String(large.substr(0, 3000).c_str()));
      s.sendContent("]}");
      s.sendContent("");
    };
    s.handleClient();
    expect(dechunk(s.client().data) == "{\"fields\":[" + large.substr(0, 3000) + "]}",
           "a chunked reply keeps its framing over partial writes");
  }
  {
    Server s;
    s.request = [&] { s.send(304, "text/css"); };
    s.handleClient();
    expect(s.client().asked.size() == 1 && endsWith(s.client().data, "\r\n\r\n"), "an empty reply: the header only");
  }
}

int main() {
  testSafeMode();
  testRetain();
  testWatchdog();
  testWifi();
  testHttp();
  testReplies();
  printf("ambz2 chip side: %d checks, %d failures\n", checks, fails);
  return fails ? 1 : 0;
}
