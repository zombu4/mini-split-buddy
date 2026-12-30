// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of "Require signed firmware" (design 23.12): src/signing.cpp, its record (src/onlineprefs.cpp), the
// factory reset (src/boot.cpp) and the three requests of src/web.cpp with its own login and origin checks (cut out by
// run.sh). A restart is signingBegin() again with a reset reason and millis() at its start.
#include <Arduino.h>
#include <memory>
#include <string>
#include "api_core.h"
#include "boot.h"
#include "config.h"
#include "onlineprefs.h"
#include "signing.h"
#include "hal/store.h"
#include "hal/wallclock.h"
#include "vault_test.h"

uint32_t fake_ms = 1000;
EspStub ESP;
BootMode gBootMode = BOOT_NORMAL;

static bool flashing = false, active = false;
bool flashWriteActive() { return flashing; }
bool onlineActive() { return active; }

// ------------------------------------------------------------------ the web server as web.cpp uses it
enum { HTTP_GET, HTTP_POST };
enum { BASIC_AUTH };
#define FACTORY_FORM_HTML ""
struct Server {
  std::string origin, host = "192.0.2.5", user, pass, body;
  int status = 0;
  int method() { return HTTP_POST; }
  String header(const char *name) { return String((std::string(name) == "Origin" ? origin : host).c_str()); }
  bool authenticate(const char *u, const char *p) { return user == u && pass == p; }
  void requestAuthentication() { status = 401; }
  void requestAuthentication(int, const char *, const String &) { status = 401; }
  void send(int code, const char *, const String &text) { status = code; body = text.s; }
} server;

#include "msb_signing.inc"

// ------------------------------------------------------------------ helpers
static const time_t NOON = 1800000000;

static int ask(void (*handler)()) {
  server.status = 0;
  server.body.clear();
  handler();
  return server.status;
}
static int off() { return ask(handleOnlineSigningOff); }
static int confirm() { return ask(handleOnlineSigningConfirm); }
static int on() { return ask(handleOnlineSigningOn); }
static bool says(const char *text) { return server.body.find(text) != std::string::npos; }

static std::string info() {
  std::string j;
  signingAppendInfo(j);
  return j;
}
static bool has(const char *text) { return info().find(text) != std::string::npos; }
static bool waiting() { return onlinePrefsLoad().offPending; }

static void reset(uint32_t reason) {
  ESP.resetInfo.reason = reason;
  fake_ms = 1000;
  signingBegin();
}
static void powerCycle() { reset(REASON_DEFAULT_RST); }
static void pass(uint32_t ms) {
  for (uint32_t t = 0; t < ms; t += 1000) {
    fake_ms += 1000;
    signingLoop();
    if (fakeWall) fakeWall++;
  }
}

// A dongle with a web login, signed firmware required, its clock set, addressed by its IP address.
static void fresh() {
  blank();
  flashing = active = false;
  configHoldWrites(false);
  gBootMode = BOOT_NORMAL;
  configDefaults(cfg);
  strcpy(cfg.web_user, "me");
  strcpy(cfg.web_pass, "secret");
  server.user = "me";
  server.pass = "secret";
  server.origin = "";
  server.host = "192.0.2.5";
  fakeWall = NOON;
  reset(REASON_SOFT_RESTART);
}

// Off, by the three steps.
static void switchOff() {
  off();
  powerCycle();
  confirm();
}

int main() {
  fresh();
  expect(signingRequired() && has("\"required\":true,\"off_step\":null,\"seconds_left\":null"), "on by default");
  expect(confirm() == 409 && says("nothing to confirm") && signingRequired(), "confirm without a request");
  powerCycle();
  expect(confirm() == 409 && signingRequired(), "a power cycle and a confirmation without a request");

  // The three steps.
  fresh();
  expect(off() == 200 && signingRequired() && waiting() && has("\"off_step\":\"power_cycle\",\"seconds_left\":600"),
         "1: the request is stored; still required");
  expect(confirm() == 409 && says("pull the dongle's plug") && signingRequired(), "no confirmation before the plug");
  pass(120000);
  powerCycle();
  expect(!waiting() && signingRequired() && has("\"off_step\":\"confirm\""), "2: power on");
  pass(30000);
  expect(confirm() == 200 && !signingRequired() && has("\"required\":false,\"off_step\":null"), "3: confirmed, off");
  expect(off() == 409 && says("off already"), "already off");
  powerCycle();
  reset(REASON_EXCEPTION_RST);
  expect(!signingRequired(), "it stays off over restarts");
  expect(on() == 200 && signingRequired(), "one request switches it on, without a power cycle");
  expect(confirm() == 409 && signingRequired(), "and the old confirmation is gone");

  // Asking again while a request is pending writes no flash and does not start its window again.
  fresh();
  off();
  pass(300000);
  const int written = fakeFlash.writes, erased = fakeFlash.erases;
  expect(off() == 200 && fakeFlash.writes == written && fakeFlash.erases == erased && has("\"seconds_left\":300"),
         "a second request: nothing changes");
  pass(301000);
  expect(!waiting(), "it ends with the first one's window");
  expect(off() == 200 && waiting() && has("\"seconds_left\":600"), "then it can be asked again");
  powerCycle();
  expect(off() == 409 && says("waits for its confirmation") && has("\"off_step\":\"confirm\""),
         "not while a confirmation waits");
  expect(confirm() == 200 && !signingRequired(), "which is still taken");

  // Only a power-on counts, and only the start that follows the request.
  for (uint32_t reason : {REASON_SOFT_RESTART, REASON_WDT_RST, REASON_EXCEPTION_RST, REASON_SOFT_WDT_RST,
                          REASON_DEEP_SLEEP_AWAKE, REASON_EXT_SYS_RST}) {
    fresh();
    off();
    reset(reason);
    expect(!waiting() && confirm() == 409 && says("nothing to confirm") && signingRequired(), "another restart");
    powerCycle();
    expect(confirm() == 409 && signingRequired(), "and the request is gone for a later power-on");
  }
  for (uint32_t reason : {REASON_DEFAULT_RST, REASON_SOFT_RESTART}) {
    fresh();
    off();
    powerCycle();
    reset(reason);
    expect(confirm() == 409 && signingRequired(), "a second restart drops the confirmation");
  }

  // The first window.
  fresh();
  off();
  pass(599000);
  expect(waiting(), "599 s: still waiting");
  pass(2000);
  expect(!waiting() && has("\"off_step\":null"), "10 minutes without the plug: dropped");
  powerCycle();
  expect(confirm() == 409 && signingRequired(), "missed window");
  fresh();
  off();
  fakeWall += 700;  // the plug stayed out
  powerCycle();
  expect(confirm() == 409 && says("nothing to confirm") && signingRequired(), "power back more than 10 minutes later");
  fresh();
  off();
  fakeWall -= 3600;
  powerCycle();
  expect(confirm() == 409 && signingRequired(), "a clock that went back");
  fresh();
  off();
  fakeWall = 0;  // not yet set after the power cycle
  powerCycle();
  expect(confirm() == 409 && says("clock is not set") && signingRequired(), "waits for the clock");
  pass(5000);
  fakeWall = NOON + 40;
  expect(confirm() == 200 && !signingRequired(), "then it is taken");
  fresh();
  fakeWall = 0;
  off();
  powerCycle();
  expect(confirm() == 200 && !signingRequired(), "a dongle that never had the time is not locked out");

  // The second window.
  fresh();
  off();
  powerCycle();
  pass(598000);
  expect(has("\"off_step\":\"confirm\""), "598 s after power-on");
  pass(3000);
  expect(confirm() == 409 && says("nothing to confirm") && signingRequired(), "more than 10 minutes after power-on");

  // Who may ask.
  fresh();
  cfg.web_user[0] = cfg.web_pass[0] = 0;
  server.user = server.pass = "";
  expect(off() == 200 && waiting(), "no web login: the request is taken");
  powerCycle();
  expect(confirm() == 200 && !signingRequired(), "and the confirmation after the plug");
  expect(on() == 200 && signingRequired(), "and switching on");
  // A Host that does not name the dongle, with an Origin that matches it: refused with and without a login.
  for (const char *user : {"", "me"}) {
    fresh();
    strcpy(cfg.web_user, user);
    strcpy(cfg.web_pass, *user ? "secret" : "");
    server.host = "attacker.example";
    server.origin = "http://attacker.example";
    expect(off() == 403 && says("name.local") && !waiting(), "a request with a foreign Host");
    server.host = "192.0.2.5";
    server.origin = "";
    off();
    powerCycle();
    server.host = "attacker.example";
    server.origin = "http://attacker.example";
    expect(confirm() == 403 && signingRequired(), "a confirmation with a foreign Host");
    server.host = "192.0.2.5";
    server.origin = "";
    expect(confirm() == 200 && !signingRequired(), "the dongle's address");
    server.host = "attacker.example";
    expect(on() == 403 && !signingRequired(), "switching on with a foreign Host");
    server.host = "192.0.2.5";
  }
  fresh();
  server.pass = "wrong";
  expect(off() == 401 && !waiting(), "not logged in");
  server.pass = "secret";
  off();
  powerCycle();
  server.pass = "wrong";
  expect(confirm() == 401 && signingRequired(), "a confirmation not logged in");
  server.pass = "secret";
  server.origin = "http://elsewhere";
  expect(confirm() == 403 && signingRequired(), "a confirmation from another site's page");
  expect(off() == 403, "a request from another site's page");
  server.origin = "http://192.0.2.5";
  expect(confirm() == 200 && !signingRequired(), "from the dongle's own page");
  server.origin = "http://elsewhere";
  expect(on() == 403 && !signingRequired(), "switching on from another site's page");
  server.origin = "";
  server.pass = "wrong";
  expect(on() == 401 && !signingRequired(), "switching on not logged in");
  fresh();
  gBootMode = BOOT_SAFE_DEFAULTS;
  expect(configSave() && vaultState() == VAULT_OK, "the stored login, in the vault too");
  configDefaults(cfg);  // six crashes: the stored login is asked for
  server.pass = "wrong";
  expect(off() == 401 && !waiting(), "safe mode: the stored login");
  server.pass = "secret";
  expect(off() == 200 && waiting(), "with it");
  fresh();
  active = true;
  expect(off() == 409 && says("online update") && !waiting(), "not during a download");
  active = false;
  flashing = true;
  expect(off() == 409 && says("busy") && !waiting(), "not during an update");
  expect(confirm() == 409 && on() == 409, "nor the others");

  // The factory reset.
  fresh();
  switchOff();
  expect(!signingRequired() && factoryReset() && signingRequired(), "the factory reset switches it on");
  fresh();
  off();
  powerCycle();
  factoryReset();
  expect(confirm() == 409 && signingRequired(), "and drops a confirmation that is waiting");
  fresh();
  off();
  factoryReset();
  powerCycle();
  expect(confirm() == 409 && signingRequired(), "and a request");

  // Flash faults and the other switches.
  fresh();
  OnlinePrefs p;
  p.daily = p.offerPre = true;
  onlinePrefsSave(p);
  switchOff();
  expect(onlinePrefsLoad().daily && onlinePrefsLoad().offerPre && !signingRequired(), "the other switches stay");
  fakeFlash.mem[hal::store::PREFS_OFFSET + 5] ^= 4;
  expect(signingRequired(), "a damaged record: required");
  fresh();
  off();
  fakeFlash.eraseFails = true;
  powerCycle();
  expect(confirm() == 409 && signingRequired() && waiting(), "a request that cannot be taken out of flash is not counted");
  fakeFlash.eraseFails = false;
  pass(2000);
  expect(!waiting() && confirm() == 409, "and is dropped as soon as flash takes it");
  fresh();
  fakeFlash.writeFails = true;
  expect(off() == 409 && says("flash write failed"), "a failed write");

  printf("require signed firmware: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
