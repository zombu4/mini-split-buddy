// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// diag.cpp - see diag.h.
#include "../../diag.h"
#include <Ticker.h>
#include <ESP8266WiFi.h>
#include <user_interface.h>
#include "../../safemode.h"

static const uint32_t RTC_DIAG_OFFSET = 104;      // blocks 104..123 (80 bytes; Esp.cpp:177 limit offset*4+size <= 512)
static const uint32_t DIAG_MAGIC = 0xD1A60102;
static const uint32_t HEARTBEAT_MS = 10000;
static const uint32_t LOOP_STALL_MS = 120000;     // MQTT discovery on a slow link feeds between publishes

struct DiagRecord {               // 20 words = 80 bytes
  uint32_t magic;
  uint32_t check;                 // xor of all other words ^ 0xFFFFFFFF
  uint32_t boots;                 // boots since the record was last lost (power loss)
  uint32_t uptime_s;              // at the last heartbeat or cause write
  uint32_t min_heap;
  uint32_t min_block;             // smallest largest-free-block seen
  uint32_t disconnects;           // station disconnect events in this run
  uint32_t last_http_age_s;       // seconds since the last HTTP request, at the last write
  int32_t rssi;
  uint8_t wifi_status;            // WiFi.status() at the last write
  uint8_t net_phase;              // netmgr phase
  uint8_t ap_on;
  uint8_t phase;                  // DiagPhase loop() was in
  uint8_t cause;                  // DiagCause
  uint8_t last_disc_reason;       // WiFiDisconnectReason of the last disconnect
  uint8_t crash_reason;           // rst_info->reason seen by the crash callback (253/254 = panic/abort paths)
  uint8_t pad;
  uint32_t reserved[9];
};
static_assert(sizeof(DiagRecord) == 80, "DiagRecord must stay 80 bytes (RTC blocks 104..123)");

static DiagRecord cur;
static DiagRecord prev;
static bool prevValid = false;
static uint32_t prevResetReason = 0, prevExcCause = 0, prevEpc1 = 0, prevExcVaddr = 0;

static volatile uint32_t passCount = 0;
static uint32_t seenCount = 0;
static uint32_t lastProgressMs = 0;
static volatile bool paused = false;
static volatile uint8_t phaseNow = PH_SETUP;
static uint32_t lastHeartbeat = 0;
static uint32_t lastHttpMs = 0;
static bool httpSeen = false;
static Ticker stallTicker;

static uint32_t checkOf(const DiagRecord &r) {
  const uint32_t *w = reinterpret_cast<const uint32_t *>(&r);
  uint32_t x = 0xFFFFFFFF;
  for (size_t i = 0; i < sizeof(DiagRecord) / 4; i++)
    if (i != 1) x ^= w[i];
  return x;
}

static void store() {
  cur.magic = DIAG_MAGIC;
  cur.check = checkOf(cur);
  ESP.rtcUserMemoryWrite(RTC_DIAG_OFFSET, reinterpret_cast<uint32_t *>(&cur), sizeof(cur));
}

// Fill the fields that are safe to read from any context (no String, no heap allocation).
static void sample() {
  cur.uptime_s = millis() / 1000;
  uint32_t h = ESP.getFreeHeap();
  if (h < cur.min_heap) cur.min_heap = h;
  uint32_t b = ESP.getMaxFreeBlockSize();
  if (b < cur.min_block) cur.min_block = b;
  cur.wifi_status = static_cast<uint8_t>(WiFi.status());
  cur.rssi = WiFi.RSSI();
  cur.phase = phaseNow;
  cur.last_http_age_s = httpSeen ? (millis() - lastHttpMs) / 1000 : 0xFFFFFFFF;
}

// os_timer callback (SDK context): runs while loop() is stuck in code that yields.
static void stallCheck() {
  if (paused) {
    lastProgressMs = millis();
    return;
  }
  uint32_t now = millis();
  if (passCount != seenCount) {
    seenCount = passCount;
    lastProgressMs = now;
    return;
  }
  if (now - lastProgressMs < LOOP_STALL_MS) return;
  cur.cause = CAUSE_LOOP_STALL;
  cur.uptime_s = now / 1000;
  cur.phase = phaseNow;
  store();
  safeModeMarkCrash();   // a stall counts toward safe mode like a crash
  // Immediate restart, the same call the core's postmortem path uses (Esp.cpp:195, postmortem.cpp:279);
  // system_restart() is deferred to SDK code that is not proven to run here.
  ESP.reset();
}

// Called from safemode.cpp's custom_crash_callback (postmortem context): fixed-size writes only.
extern "C" void diag_crash_hook(uint32_t reason) {
  cur.cause = CAUSE_CRASH;
  cur.crash_reason = static_cast<uint8_t>(reason);
  cur.uptime_s = millis() / 1000;
  cur.phase = phaseNow;
  store();
}

void diagBegin() {
  DiagRecord r;
  ESP.rtcUserMemoryRead(RTC_DIAG_OFFSET, reinterpret_cast<uint32_t *>(&r), sizeof(r));
  prevValid = r.magic == DIAG_MAGIC && r.check == checkOf(r);
  if (prevValid) prev = r;
  const rst_info *ri = ESP.getResetInfoPtr();   // previous reset, copied by the core at boot
  prevResetReason = ri->reason;
  prevExcCause = ri->exccause;
  prevEpc1 = ri->epc1;
  prevExcVaddr = ri->excvaddr;

  memset(&cur, 0, sizeof(cur));
  cur.boots = prevValid ? prev.boots + 1 : 1;
  cur.min_heap = 0xFFFFFFFF;
  cur.min_block = 0xFFFFFFFF;
  cur.phase = PH_SETUP;
  sample();
  store();
  lastProgressMs = millis();
  lastHeartbeat = millis();
  stallTicker.attach_ms(5000, stallCheck);
}

void diagLoop() {
  passCount++;
  phaseNow = PH_IDLE;
  uint32_t now = millis();
  if (now - lastHeartbeat >= HEARTBEAT_MS) {
    lastHeartbeat = now;
    sample();
    store();
  }
}

void diagHeapSample() {
  sample();
  store();
}

void diagSetPhase(DiagPhase p) { phaseNow = p; }
void diagFeed() { passCount++; }
void diagPause(bool p) { paused = p; }
void diagNoteHttp() { lastHttpMs = millis(); httpSeen = true; }
void diagNoteDisconnect(uint8_t reason) { cur.disconnects++; cur.last_disc_reason = reason; }
void diagSetNet(uint8_t phase, bool apOn) { cur.net_phase = phase; cur.ap_on = apOn ? 1 : 0; }
uint32_t diagDisconnects() { return cur.disconnects; }

void diagRecordCause(DiagCause c) {
  if (c == CAUSE_REBOOT && cur.cause != CAUSE_NONE) c = static_cast<DiagCause>(cur.cause);  // keep the real cause
  sample();
  cur.cause = c;
  store();
}

static const char *phaseName(uint8_t p) {
  static const char *const n[] = {"setup", "ota", "web", "net", "safemode", "aux", "detect", "bridge", "mqtt",
                                  "button", "led", "reboot", "idle"};
  return p < sizeof(n) / sizeof(n[0]) ? n[p] : "unknown";
}

static const char *causeName(uint8_t c) {
  switch (c) {
    case CAUSE_NONE: return "none";
    case CAUSE_NET_WATCHDOG: return "network watchdog";
    case CAUSE_LOOP_STALL: return "loop stall";
    case CAUSE_CRASH: return "crash";
    case CAUSE_REBOOT: return "requested reboot";
    default: return "unknown";
  }
}

static const char *wifiName(uint8_t s) {
  switch (s) {
    case WL_IDLE_STATUS: return "idle";
    case WL_NO_SSID_AVAIL: return "no ssid";
    case WL_CONNECTED: return "connected";
    case WL_CONNECT_FAILED: return "connect failed";
    case WL_WRONG_PASSWORD: return "wrong password";
    case WL_DISCONNECTED: return "disconnected";
    default: return "other";
  }
}

String diagPrevJson() {
  String j = "{\"valid\":" + String(prevValid ? "true" : "false");
  j += ",\"reset_reason_code\":" + String(prevResetReason);
  j += ",\"exccause\":" + String(prevExcCause);
  j += ",\"epc1\":\"0x" + String(prevEpc1, HEX) + "\"";
  j += ",\"excvaddr\":\"0x" + String(prevExcVaddr, HEX) + "\"";
  if (prevValid) {
    j += ",\"cause\":\"" + String(causeName(prev.cause)) + "\"";
    j += ",\"crash_reason\":" + String(prev.crash_reason);
    j += ",\"uptime_s\":" + String(prev.uptime_s);
    j += ",\"phase\":\"" + String(phaseName(prev.phase)) + "\"";
    j += ",\"min_heap\":" + String(prev.min_heap);
    j += ",\"min_block\":" + String(prev.min_block);
    j += ",\"wifi\":\"" + String(wifiName(prev.wifi_status)) + "\"";
    j += ",\"rssi\":" + String(prev.rssi);
    j += ",\"net_phase\":" + String(prev.net_phase);
    j += ",\"ap_on\":" + String(prev.ap_on ? "true" : "false");
    j += ",\"disconnects\":" + String(prev.disconnects);
    j += ",\"last_disc_reason\":" + String(prev.last_disc_reason);
    j += ",\"last_http_age_s\":" + String(prev.last_http_age_s == 0xFFFFFFFF ? -1 : (int32_t)prev.last_http_age_s);
    j += ",\"boots\":" + String(prev.boots);
  }
  j += ",\"disconnects_now\":" + String(cur.disconnects);
  j += "}";
  return j;
}

String diagPrevText() {
  if (!prevValid) return F("no record (power-on, or the previous firmware kept none)");
  String s = String(causeName(prev.cause)) + " after " + String(prev.uptime_s) + " s in " + phaseName(prev.phase) +
             ", wifi " + wifiName(prev.wifi_status) + ", min heap " + String(prev.min_heap) + ", min block " +
             String(prev.min_block) + ", disconnects " + String(prev.disconnects);
  if (prev.cause == CAUSE_CRASH)
    s += ", crash reason " + String(prev.crash_reason) + ", exccause " + String(prevExcCause) + ", epc1 0x" +
         String(prevEpc1, HEX);
  return s;
}
