// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of src/proto/midea_frame.cpp and src/proto/proto_midea.cpp.
//
// Expected bytes come from an independent oracle script, kept outside this repository. Command:
//   python3 oracle.py <checkout of dudanov/MideaUART>      (MIT license)
// It implements the algorithms straight from that source:
//   CRC-8      table parsed from src/Frame/FrameData.cpp:18-35, applied as in FrameData.cpp:36-39 (the script also
//              checked that the bitwise loop with 0x8C gives that table)
//   frame      include/Frame/Frame.h:14, src/Frame/Frame.cpp:6-20 (length, sync, checksum)
//   query      include/Appliance/AirConditioner/StatusData.h:142-144
//   set        StatusData.h:69-75, 88, 92, 110-136, src/Appliance/AirConditioner/StatusData.cpp:18-26, 42-49, 74-97,
//              field order of src/Appliance/AirConditioner/AirConditioner.cpp:62-97
//   status     StatusData.h:82, 91, 115-135, StatusData.cpp:7-16, 28-37, 51-72
//   network    include/Frame/FrameData.h:43-50, src/Frame/FrameData.cpp:48-53, src/Appliance/ApplianceBase.cpp:122-131
//   caps       StatusData.h:161-169, src/Appliance/AirConditioner/Capabilities.cpp:11-34, 36-57, 250-257
// The source contains no captured example frame, so every vector here is an oracle vector.
// Build and run: sh test/native/run.sh
#include "acuart.h"
#include "proto/midea_frame.h"
#include "proto/proto_midea.h"
#include <ESP8266WiFi.h>
#include <vector>

uint32_t fake_ms = 1000;
EspStub ESP;
WiFiStub WiFi;

// ---- UART stub: a byte queue from the "unit" and a capture of what the module sends.
static std::vector<uint8_t> fromAc, sent;
bool acUartActive() { return true; }
static bool canSend = true;  // false: a receive-only wiring
bool acUartCanSend() { return canSend; }
int acUartAvailable() { return (int)fromAc.size(); }
int acUartRead() { if (fromAc.empty()) return -1; int b = fromAc.front(); fromAc.erase(fromAc.begin()); return b; }
size_t acUartWrite(const uint8_t *b, size_t n) { sent.insert(sent.end(), b, b + n); return n; }
void bridgeForward(uint8_t) {}  // no TCP bridge client here; test_detect.cpp covers the bridge

static int fails = 0, checks = 0;
static void expect(bool ok, const char *what) { checks++; if (!ok) { fails++; printf("FAIL: %s\n", what); } }
static std::vector<uint8_t> hx(const char *s) {
  std::vector<uint8_t> v; unsigned x; int n;
  while (sscanf(s, " %2x%n", &x, &n) == 1) { v.push_back((uint8_t)x); s += n; }
  return v;
}
static bool bytesAre(const uint8_t *b, size_t n, const char *h) {
  bool ok = std::vector<uint8_t>(b, b + n) == hx(h);
  if (!ok) { printf("  got:"); for (size_t i = 0; i < n; i++) printf(" %02X", b[i]); printf("\n  want: %s\n", h); }
  return ok;
}
static bool sentIs(const char *h) { bool ok = bytesAre(sent.data(), sent.size(), h); sent.clear(); return ok; }
static void feed(const char *h) { auto v = hx(h); fromAc.insert(fromAc.end(), v.begin(), v.end()); }
static void run(int n = 1) { for (int i = 0; i < n; i++) { mideaProtocol().loop(); fake_ms += 1; } }
static bool near(float a, float b) { return a > b - 0.01f && a < b + 0.01f; }

// ---- Oracle vectors.
// Status query, message id 0, protocol byte 0; and id 5 with protocol byte 3.
static const char *QUERY0 =
    "AA 21 AC 8D 00 00 00 00 00 03 41 81 00 FF 03 FF 00 02 00 00 00 00 00 00 00 00 00 00 00 00 03 00 37 A4";
static const char *QUERY5_P3 =
    "AA 21 AC 8D 00 00 00 00 03 03 41 81 00 FF 03 FF 00 02 00 00 00 00 00 00 00 00 00 00 00 00 03 05 08 CB";
// Status reply (type 0x03): power on, cool, 24 C, fan 80, swing vertical, indoor byte 101 with tenths 3 (25.3 C),
// outdoor byte 40 (-5 C).
static const char *STATUS =
    "AA 23 AC 8F 00 00 00 00 00 03 C0 01 48 50 00 00 00 3C 00 00 00 65 28 00 00 03 00 00 00 00 00 00 00 00 68 12";
// The same with power off.
static const char *STATUS_OFF =
    "AA 23 AC 8F 00 00 00 00 00 03 C0 00 48 50 00 00 00 3C 00 00 00 65 28 00 00 03 00 00 00 00 00 00 00 00 FA 81";
// The same with fan byte 7, which is not in the source's fan list.
static const char *STATUS_FAN7 =
    "AA 23 AC 8F 00 00 00 00 00 03 C0 01 48 07 00 00 00 3C 00 00 00 65 28 00 00 03 00 00 00 00 00 00 00 00 0A B9";
// Fan 30 (low), half degree bit, new temperature field 13 (25.5 C), Fahrenheit flag (indoor 25.5, outdoor -5).
static const char *STATUS_VARIANT =
    "AA 23 AC 8F 00 00 00 00 00 03 C0 01 58 1E 00 00 00 3C 00 00 04 65 28 0D 00 03 00 00 00 00 00 00 00 00 84 07";
// Answer to a set frame (type 0x02) with the turbo preset bit (data byte 8 bit 5), otherwise STATUS.
static const char *REPLY_TURBO =
    "AA 23 AC 8F 00 00 00 00 00 02 C0 01 48 50 00 00 00 3C 20 00 00 65 28 00 00 03 00 00 00 00 00 00 00 00 78 E3";
// From STATUS: heat, 22.5 C, fan low, swing both, no preset, no beep.
static const char *SET_HEAT =
    "AA 23 AC 8F 00 00 00 00 00 02 40 03 96 28 00 00 00 3F 00 00 00 00 00 00 00 00 00 00 0A 00 00 00 00 00 D5 81";
// From STATUS: eco preset (fan goes to auto).
static const char *SET_ECO =
    "AA 23 AC 8F 00 00 00 00 00 02 40 03 48 66 00 00 00 3C 00 80 00 00 00 00 00 00 00 00 00 00 00 00 00 00 33 C0";
// Reply to a set frame with eco reported on (data byte 9 bit 4) and fan auto, otherwise STATUS.
static const char *REPLY_ECO =
    "AA 23 AC 8F 00 00 00 00 00 02 C0 01 48 66 00 00 00 3C 00 10 00 65 28 00 00 03 00 00 00 00 00 00 00 00 AC A9";
// Reply to a set frame (type 0x02) with the values of STATUS.
static const char *REPLY_COOL =
    "AA 23 AC 8F 00 00 00 00 00 02 C0 01 48 50 00 00 00 3C 00 00 00 65 28 00 00 03 00 00 00 00 00 00 00 00 68 13";
// From REPLY_ECO: eco off, nothing else changed.
static const char *SET_ECO_OFF =
    "AA 23 AC 8F 00 00 00 00 00 02 40 03 48 66 00 00 00 3C 00 10 00 00 00 00 00 00 00 00 00 00 00 00 00 00 ED 76";
// From REPLY_TURBO, mode cool -> heat: first without the preset, then with it.
static const char *SET_TURBO_FIRST =
    "AA 23 AC 8F 00 00 00 00 00 02 40 03 88 66 00 00 00 3C 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 E6 4D";
static const char *SET_TURBO_SECOND =
    "AA 23 AC 8F 00 00 00 00 00 02 40 03 88 66 00 00 00 3C 20 00 02 00 00 00 00 00 00 00 00 00 00 00 00 00 AE 63";
// Network frames: connected, RSSI -70 dBm (level 3), address bytes 1, 2, 3, 4; answer to 0x63 and the 0x0D notify.
static const char *NET_63 =
    "AA 1F AC B3 00 00 00 00 00 63 01 01 03 04 03 02 01 FF 00 00 00 00 00 00 00 00 00 00 00 00 02 0F";
static const char *NET_0D =
    "AA 1F AC B3 00 00 00 00 00 0D 01 01 03 04 03 02 01 FF 00 00 00 00 00 00 00 00 00 00 00 00 02 65";
// A network query from the unit (type 0x63, data 00 and its CRC-8).
static const char *UNIT_63 = "AA 0C AC A0 00 00 00 00 00 63 00 00 45";
// Capability request and its follow-up.
static const char *CAPS_QUERY = "AA 0E AC A2 00 00 00 00 00 03 B5 01 11 8E 4C";
static const char *CAPS_QUERY2 = "AA 0F AC A3 00 00 00 00 00 03 B5 01 01 00 7F 69";
// Capability reply: silky cool; cool 17..30, auto 18..29, heat 16..31; active clean on.
static const char *CAPS_REPLY =
    "AA 1E AC B2 00 00 00 00 00 03 B5 03 18 00 01 01 25 02 06 22 3C 24 3A 20 3E 39 00 01 01 BF 6E";
// Capability reply that announces more: cool 13..30, auto 17..30, heat 16..31, then 01 00.
static const char *CAPS_REPLY_MORE =
    "AA 18 AC B4 00 00 00 00 00 03 B5 01 25 02 06 1A 3C 22 3C 20 3E 01 00 D7 B8";
// The rest: active clean on and two other records.
static const char *CAPS_REPLY_2 =
    "AA 19 AC B5 00 00 00 00 00 03 B5 03 39 00 01 01 18 00 01 01 30 00 01 01 E0 64";
// STATUS with heat and set point 16, and with heat and set point 31 (new temperature field 19).
static const char *STATUS_HEAT16 =
    "AA 23 AC 8F 00 00 00 00 00 03 C0 01 80 50 00 00 00 3C 00 00 00 65 28 00 00 03 00 00 00 00 00 00 00 00 77 CB";
static const char *STATUS_HEAT31 =
    "AA 23 AC 8F 00 00 00 00 00 03 C0 01 8E 50 00 00 00 3C 00 00 00 65 28 13 00 03 00 00 00 00 00 00 00 00 71 B0";
// Mode cool from those two: set point 17 and 30.
static const char *SET_COOL17 =
    "AA 23 AC 8F 00 00 00 00 00 02 40 03 41 50 00 00 00 3C 00 00 00 00 00 00 00 00 00 00 05 00 00 00 00 00 89 02";
static const char *SET_COOL30 =
    "AA 23 AC 8F 00 00 00 00 00 02 40 03 4E 50 00 00 00 3C 00 00 00 00 00 00 00 00 00 00 12 00 00 00 00 00 45 2C";
// Capability replies: cool 17..30, auto 40..20 (empty), heat 18..28; and all three pairs 40..20.
static const char *CAPS_REPLY_BAD_AUTO =
    "AA 1A AC B6 00 00 00 00 00 03 B5 02 18 00 01 01 25 02 06 22 3C 50 28 24 38 98 B9";
static const char *CAPS_REPLY_NONE_USABLE =
    "AA 1A AC B6 00 00 00 00 00 03 B5 02 18 00 01 01 25 02 06 50 28 50 28 50 28 1D FE";

static void testFrames() {
  uint8_t f[MIDEA_FRAME_MAX];
  // query_frame_bytes
  size_t n = mideaBuildQuery(f, 0);
  expect(bytesAre(f, n, QUERY0), "query_frame_bytes id 0");
  n = mideaBuildQuery(f, 5, 3);
  expect(bytesAre(f, n, QUERY5_P3), "query_frame_bytes id 5 protocol 3");
  // crc8_known: the CRC-8 over the 22 query data bytes is 0x37.
  auto q = hx(QUERY0);
  expect(mideaCrc8(q.data() + MIDEA_OFS_DATA, 22) == 0x37, "crc8_known");
  // A data block followed by its own CRC-8 gives 0 (include/Frame/FrameData.h:28).
  expect(mideaCrc8(q.data() + MIDEA_OFS_DATA, 23) == 0x00, "crc8 over data and crc is 0");

  // Validity.
  expect(mideaFrameValid(q.data(), q.size()), "query valid");
  auto bad = hx(STATUS);
  bad.back() ^= 0x01;
  expect(!mideaFrameValid(bad.data(), bad.size()), "bad_cs_rejected");
  ClimateState st = {};
  expect(!mideaDecodeStatus(bad.data(), bad.size(), st) && !st.valid, "bad_cs_rejected: no decode");
  auto shortF = hx(STATUS);
  expect(!mideaFrameValid(shortF.data(), shortF.size() - 1), "truncated frame rejected");
  expect(!mideaDecodeStatus(q.data(), q.size(), st), "query is not a status");

  // status_decode
  auto s = hx(STATUS);
  expect(mideaDecodeStatus(s.data(), s.size(), st), "status_decode ok");
  expect(st.valid && st.mode == CL_COOL, "status_decode cool");
  expect(st.target == 24.0f, "status_decode 24.0");
  expect(st.fan == CF_HIGH, "status_decode fan high");
  expect(st.swing == CS_VERTICAL, "status_decode swing vertical");
  expect(near(st.room, 25.3f), "status_decode indoor 25.3");
  expect(near(st.outdoor, -5.0f), "status_decode outdoor -5");
  auto off = hx(STATUS_OFF);
  expect(mideaDecodeStatus(off.data(), off.size(), st) && st.mode == CL_OFF, "status off");
  // An unlisted fan byte: mode and temperatures are taken, the fan keeps its previous value and is counted.
  st.fan = CF_QUIET;
  uint8_t unknown = 9;
  auto f7 = hx(STATUS_FAN7);
  expect(mideaDecodeStatus(f7.data(), f7.size(), st, &unknown), "unknown fan: decoded");
  expect(st.valid && st.mode == CL_COOL && st.target == 24.0f && near(st.room, 25.3f), "unknown fan: rest taken");
  expect(st.fan == CF_QUIET && unknown == 1, "unknown fan: kept and counted");
  auto v = hx(STATUS_VARIANT);
  expect(mideaDecodeStatus(v.data(), v.size(), st), "variant ok");
  expect(st.fan == CF_LOW && st.target == 25.5f && near(st.room, 25.5f) && near(st.outdoor, -5.0f), "variant fields");

  // Short replies, built here as input: data bytes 0..10 and the check byte carry no temperature bytes.
  uint8_t shortData[12] = {0xC0, 0x01, 0x48, 0x50, 0, 0, 0, 0x3C, 0, 0, 0, 0};
  shortData[11] = mideaCrc8(shortData, 11);
  n = mideaBuildFrame(f, MIDEA_T_QUERY, 0, shortData, sizeof(shortData));
  expect(mideaDecodeStatus(f, n, st), "short status decoded");
  expect(st.mode == CL_COOL && st.target == 24.0f, "short status: mode and target");
  expect(std::isnan(st.room) && std::isnan(st.outdoor), "short status: no temperatures");
  shortData[10] = mideaCrc8(shortData, 10);
  n = mideaBuildFrame(f, MIDEA_T_QUERY, 0, shortData, 11);
  expect(!mideaDecodeStatus(f, n, st), "reply without byte 10 is not a status");

  // Set frame built from the decoded raw status.
  MideaStatus ms;
  expect(mideaParseStatus(s.data(), s.size(), ms) && ms.preset == MP_NONE, "parse status");
  MideaSet set;
  memcpy(set.status, ms.raw, sizeof(set.status));
  set.mode = MM_HEAT;
  set.target = 22.5f;
  set.fan = MIDEA_FAN_LOW;
  set.swing = MIDEA_SWING_BOTH;
  set.preset = MP_NONE;
  set.beeper = false;
  set.proto = 0;
  n = mideaBuildSet(set, f);
  expect(bytesAre(f, n, SET_HEAT), "set heat 22.5 low both");

  // Network frames and the RSSI levels.
  const uint8_t ip[4] = {1, 2, 3, 4};
  n = mideaBuildNetwork(f, MIDEA_T_QUERY_NETWORK, 0, true, 3, ip);
  expect(bytesAre(f, n, NET_63), "network answer 0x63");
  expect(mideaSignalLevel(-62) == 4 && mideaSignalLevel(-63) == 3 && mideaSignalLevel(-75) == 2 &&
         mideaSignalLevel(-88) == 1, "signal levels");
}

// The link driver: notify first, status poll, 0x63 answer, set frames, retries, presets, listen-only.
static void testDriver() {
  AcProtocol &p = mideaProtocol();
  String err;
  WiFi.connected = true;
  WiFi.rssi = -70;
  WiFi.ip = IPAddress(1, 2, 3, 4);
  fromAc.clear();
  sent.clear();

  uint8_t pr[64];
  size_t pn = p.probe(pr, sizeof(pr));
  expect(bytesAre(pr, pn, QUERY0), "probe is the status query");
  expect(p.line().baud == 9600 && p.line().parity == 'N' && p.line().data_bits == 8 && p.line().stop_bits == 1,
         "line 9600 8N1");

  p.begin();
  run();
  expect(sentIs(NET_0D), "network notify first");
  expect(!p.frameSeen() && !p.linkUp(), "nothing received yet");
  run(5);
  expect(sent.empty(), "1000 ms period after a frame");
  fake_ms += 1000;
  run(2);
  expect(sentIs(QUERY0), "status query, id 0");

  feed(STATUS);
  run();
  expect(p.frameSeen() && p.linkUp(), "status answer received");
  const ClimateState &st = p.state();
  expect(st.valid && st.mode == CL_COOL && st.target == 24.0f && st.fan == CF_HIGH, "state from the answer");
  expect(sent.empty(), "nothing sent on the answer");
  String ex;
  p.extrasJson(ex);
  expect(!strcmp(ex.c_str(), "{\"eco\":false,\"turbo\":false,\"sleep\":false,\"freeze_protection\":false,"
                             "\"fahrenheit\":false,\"beeper\":false}"),
         "extras json");

  feed(UNIT_63);
  run();
  expect(sentIs(NET_63), "0x63 answered at once");

  ClimateCommand c;
  c.mode = CL_HEAT;
  c.target = 22.5f;
  c.fan = CF_LOW;
  c.swing = CS_BOTH;
  expect(p.apply(c, err), "apply heat");
  ClimateCommand badT;
  badT.target = 50.0f;
  expect(!p.apply(badT, err), "target out of range refused");
  fake_ms += 1000;
  run();
  expect(sentIs(SET_HEAT), "set frame");
  // No answer: resent after 2000 ms, three sends in all, then the link is down.
  fake_ms += 2000;
  run();
  expect(sentIs(SET_HEAT), "set frame, second send");
  fake_ms += 2000;
  run();
  expect(sentIs(SET_HEAT), "set frame, third send");
  fake_ms += 2000;
  run();
  expect(sent.empty() && !p.linkUp(), "given up after three sends");

  // The link is down now: commands are refused until the unit reports again.
  expect(!p.apply(c, err), "apply refused without a link");
  expect(!p.applyExtra("eco", "on", err), "extra refused without a link");
  run();  // the next status query goes out
  expect(!sent.empty(), "polling goes on");
  sent.clear();
  feed(STATUS);
  run();
  expect(p.linkUp(), "link back");

  expect(p.applyExtra("eco", "on", err), "eco on in cool");
  expect(!p.applyExtra("eco", "maybe", err), "bad switch value");
  expect(!p.applyExtra("clean", "on", err), "unknown extra");
  ExtraInfo info;
  for (const char *k : {"eco", "turbo", "sleep"}) expect(p.extraInfo(k, info) && info.kind == EX_BOOL && info.available, k);
  expect(!p.extraInfo("clean", info) && !p.extraInfo("last_error", info), "no description for other keys");
  fake_ms += 1000;
  run();
  expect(sentIs(SET_ECO), "eco set frame");
  feed(REPLY_TURBO);
  run();
  expect(p.linkUp(), "set answered");
  p.extrasJson(ex);
  expect(!strcmp(ex.c_str(), "{\"eco\":false,\"turbo\":true,\"sleep\":false,\"freeze_protection\":false,"
                             "\"fahrenheit\":false,\"beeper\":false}"),
         "turbo preset reported");

  ClimateCommand heat;
  heat.mode = CL_HEAT;
  expect(p.apply(heat, err), "apply heat with turbo preset");
  fake_ms += 1000;
  run();
  expect(sentIs(SET_TURBO_FIRST), "mode change: frame without the preset first");
  feed(REPLY_TURBO);
  run();
  fake_ms += 1000;
  run();
  expect(sentIs(SET_TURBO_SECOND), "then the frame with the preset");

  // Listen-only: no 0x63 answer, no notify, no poll; frames still count.
  p.setListenOnly(true);
  uint32_t before = p.trafficCount();
  feed(UNIT_63);
  feed(STATUS_OFF);
  fake_ms += 3UL * 60UL * 1000UL;
  run(5);
  expect(sent.empty(), "listen-only sends nothing");
  expect(p.trafficCount() == before + 2, "listen-only counts the frames");
  expect(p.state().mode == CL_OFF, "listen-only still decodes status replies");
  expect(!p.apply(heat, err), "listen-only refuses commands");
  p.setListenOnly(false);
  run();
  expect(sentIs(NET_0D), "notify again when sending is allowed");
  p.end();
}

// Start the driver and let it poll, give it that status, and leave the 1000 ms period behind.
static void startWith(const char *status) {
  AcProtocol &p = mideaProtocol();
  fromAc.clear();
  p.begin();
  run();          // notify
  fake_ms += 1000;
  run(2);         // status query
  feed(status);
  run();
  sent.clear();
  fake_ms += 1000;
}

// The mode beside a cleared power bit, for "power on".
static void testStoredMode() {
  AcProtocol &p = mideaProtocol();
  p.begin();
  expect(p.storedMode() == -1 && !p.powerDirect(), "stored mode: none before a status");
  p.end();
  startWith(STATUS_OFF);  // data byte 2 = 48: mode bits 2 (cool), power bit clear
  expect(p.state().mode == CL_OFF && p.storedMode() == CL_COOL, "stored mode: cool while off");
  p.end();
}

// Extras changed while a set command is on the wire are judged on what that command asks for.
static void testInFlight() {
  AcProtocol &p = mideaProtocol();
  String err;
  startWith(STATUS);
  expect(p.applyExtra("eco", "on", err), "in flight: eco on");
  run();
  expect(sentIs(SET_ECO), "in flight: eco set sent");
  expect(p.applyExtra("eco", "off", err), "in flight: eco off before the reply");
  feed(REPLY_ECO);
  run();
  fake_ms += 1000;
  run();
  expect(sentIs(SET_ECO_OFF), "in flight: eco switched off after the reply");
  p.end();

  startWith(STATUS_OFF);
  ClimateCommand cool;
  cool.mode = CL_COOL;
  expect(p.apply(cool, err), "in flight: mode cool");
  run();
  expect(!sent.empty(), "in flight: mode set sent");
  sent.clear();
  expect(p.applyExtra("eco", "on", err), "in flight: eco allowed in the mode on the wire");
  feed(REPLY_COOL);
  run();
  fake_ms += 1000;
  run();
  expect(sentIs(SET_ECO), "in flight: eco sent after the mode");
  p.end();
}

// Set points without a capability report: 16.0 .. 30.0 C is taken, half a degree outside is refused.
static void testTargetRange() {
  AcProtocol &p = mideaProtocol();
  String err;
  startWith(STATUS);
  ClimateCommand c;
  c.target = 16.0f;
  expect(p.apply(c, err), "lowest set point accepted");
  c.target = 15.5f;
  expect(!p.apply(c, err), "below the lowest set point refused");
  c.target = 30.0f;
  expect(p.apply(c, err), "highest set point accepted");
  c.target = 30.5f;
  expect(!p.apply(c, err), "above the highest set point refused");
  float lo = 0, hi = 0;
  p.targetRange(CL_HEAT, lo, hi);
  expect(lo == 16.0f && hi == 30.0f, "target range");
  p.end();

  // 16 C in a set frame: byte 18 carries 16 - 12 = 4, the byte 2 field 1 (StatusData.cpp:19-25).
  uint8_t f[MIDEA_FRAME_MAX];
  MideaSet set = {};
  set.mode = MM_COOL;
  set.target = 16.0f;
  set.fan = -1;
  set.swing = -1;
  mideaBuildSet(set, f);
  expect(f[MIDEA_OFS_DATA + 18] == 4 && (f[MIDEA_OFS_DATA + 2] & 0x1F) == 1, "16 C encoded");
}

// Whether a command with this mode (-1 = none) and set point is accepted.
static bool takes(int8_t mode, float target) {
  ClimateCommand c;
  c.mode = mode;
  c.target = target;
  String err;
  return mideaProtocol().apply(c, err);
}

// Capability request and reply frames.
static void testCapabilityFrames() {
  uint8_t f[MIDEA_FRAME_MAX];
  size_t n = mideaBuildCapabilityQuery(f, false);
  expect(bytesAre(f, n, CAPS_QUERY), "capability request");
  n = mideaBuildCapabilityQuery(f, true);
  expect(bytesAre(f, n, CAPS_QUERY2), "capability follow-up request");

  MideaCaps caps = {};
  bool more = true;
  auto r = hx(CAPS_REPLY);
  expect(mideaParseCapabilities(r.data(), r.size(), caps, more) && !more, "capability reply");
  expect(caps.temperatures && caps.cool.min == 17.0f && caps.cool.max == 30.0f, "cool limits");
  expect(caps.autom.min == 18.0f && caps.autom.max == 29.0f, "auto limits");
  expect(caps.heat.min == 16.0f && caps.heat.max == 31.0f, "heat limits");
  expect(caps.activeClean, "active clean");
  auto s = hx(STATUS);
  expect(!mideaParseCapabilities(s.data(), s.size(), caps, more), "a status is not a capability reply");

  // A record that claims more bytes than the reply has is not read.
  uint8_t cut[14] = {0xB5, 0x01, 0x25, 0x02, 0x20, 0x22, 0x3C, 0x22, 0x3C, 0x22, 0x3C, 0, 0, 0};
  cut[13] = mideaCrc8(cut, 13);
  n = mideaBuildFrame(f, MIDEA_T_QUERY, 0, cut, sizeof(cut));
  caps = MideaCaps{};
  expect(mideaParseCapabilities(f, n, caps, more) && !caps.temperatures && !more, "overlong record ignored");
}

// The limits reported by the unit replace the default range, mode by mode.
static void testCapabilities() {
  AcProtocol &p = mideaProtocol();
  startWith(STATUS);
  expect(!(p.caps() & CAP_SELF_CLEAN), "no self clean before the report");
  run();
  expect(sentIs(CAPS_QUERY), "capability request after the first status");
  feed(CAPS_REPLY);
  run();
  expect(sent.empty(), "nothing to follow up");
  expect(!(p.caps() & CAP_SELF_CLEAN), "a reported active clean gives no start command");
  expect(!takes(-1, 16.5f), "the unit's mode (cool) sets the limit");
  expect(!takes(CL_COOL, 16.5f) && !takes(CL_COOL, 30.5f), "outside cool 17..30");
  expect(!takes(CL_HEAT, 15.5f) && !takes(CL_HEAT, 31.5f), "outside heat 16..31");
  expect(!takes(CL_AUTO, 17.5f) && !takes(CL_AUTO, 29.5f), "outside auto 18..29");
  expect(!takes(CL_DRY, 15.5f) && !takes(CL_DRY, 31.5f), "outside the widest range");
  expect(takes(CL_DRY, 31.0f), "dry takes the widest range");
  expect(takes(CL_COOL, 17.0f) && takes(CL_COOL, 30.0f), "cool limits accepted");
  expect(takes(CL_AUTO, 18.0f) && takes(CL_AUTO, 29.0f), "auto limits accepted");
  expect(takes(CL_HEAT, 16.0f) && takes(CL_HEAT, 31.0f), "heat limits accepted");
  expect(!takes(CL_COOL, NAN), "mode change refused while the queued set point does not fit it");
  p.end();

  // A set point queued under the default range that the report then excludes is not sent.
  startWith(STATUS);
  run();
  sent.clear();
  expect(takes(-1, 16.0f), "16 accepted before the report");
  feed(CAPS_REPLY);
  run();
  fake_ms += 1000;
  run(2);
  expect(sent.size() > MIDEA_OFS_TYPE && sent[MIDEA_OFS_TYPE] == MIDEA_T_QUERY, "no set frame for it");
  p.end();

  // Two replies add up; a reported minimum below 16 does not lower the limit.
  startWith(STATUS);
  run();
  sent.clear();
  feed(CAPS_REPLY_MORE);
  run();
  expect(sentIs(CAPS_QUERY2), "follow-up sent at once");
  feed(CAPS_REPLY_2);
  run();
  fake_ms += 2000;
  run();
  expect(sent.empty() || sent[MIDEA_OFS_DATA] != MIDEA_ID_CAPABILITIES, "the second reply ends the request");
  expect(takes(CL_COOL, 16.0f) && !takes(CL_COOL, 15.5f), "16 stays the lowest");
  p.end();
}

// The capability request: resends, no answer, a dropped link, listen-only.
static void testCapabilityRequest() {
  AcProtocol &p = mideaProtocol();
  startWith(STATUS);
  run();
  expect(sentIs(CAPS_QUERY), "caps: first send");
  fake_ms += 2000;
  run();
  expect(sentIs(CAPS_QUERY), "caps: second send");
  fake_ms += 2000;
  run();
  expect(sentIs(CAPS_QUERY), "caps: third send");
  fake_ms += 2000;
  run();
  expect(sent.empty() && p.linkUp(), "caps: no answer leaves the link up");
  expect(takes(-1, 16.0f) && !takes(-1, 30.5f), "caps: default range kept");
  p.end();

  startWith(STATUS);
  run();
  sent.clear();
  fake_ms += 2000;
  run();
  fake_ms += 2000;
  run();
  fake_ms += 2000;
  run();
  sent.clear();
  run();          // status query
  feed(STATUS);
  run();
  sent.clear();
  fake_ms += 1000;
  run(2);
  expect(sent.size() > MIDEA_OFS_DATA && sent[MIDEA_OFS_DATA] == 0x41, "caps: not asked again on the same link");
  p.end();

  // The link drops while the request is open: it is asked again when the unit is back.
  startWith(STATUS);
  run();
  sent.clear();
  fake_ms += 10000;
  run();
  expect(sent.empty() && !p.linkUp(), "caps: link dropped");
  run();          // status query
  feed(STATUS);
  run();
  sent.clear();
  fake_ms += 1000;
  run();
  expect(sentIs(CAPS_QUERY), "caps: asked again");
  p.end();

  // Listen-only never asks; the request goes out after sending is allowed again.
  fromAc.clear();
  sent.clear();
  p.setListenOnly(true);
  p.begin();
  feed(STATUS);
  run();
  fake_ms += 5000;
  run(3);
  expect(sent.empty(), "caps: none in listen-only");
  p.setListenOnly(false);
  run();          // notify
  fake_ms += 1000;
  run(2);         // status query
  feed(STATUS);
  run();
  sent.clear();
  fake_ms += 1000;
  run();
  expect(sentIs(CAPS_QUERY), "caps: asked once sending is allowed");
  p.end();
}

// Poll, take the status, and send the capability request that follows it.
static void askCaps(const char *status) {
  startWith(status);
  run();
  sent.clear();
}

// A follow-up that is lost is sent again when the resent first request is answered; one that is always lost ends the
// request after the third timeout.
static void testCapabilityFollowUpLost() {
  AcProtocol &p = mideaProtocol();
  askCaps(STATUS);
  feed(CAPS_REPLY_MORE);
  run();
  expect(sentIs(CAPS_QUERY2), "lost follow-up: first follow-up");
  for (int i = 0; i < 2; i++) {
    fake_ms += 2000;
    run();
    expect(sentIs(CAPS_QUERY), "lost follow-up: first request resent");
    feed(CAPS_REPLY_MORE);
    run();
    expect(sentIs(CAPS_QUERY2), "lost follow-up: follow-up sent again");
  }
  fake_ms += 2000;
  run();
  expect(sent.empty() && p.linkUp(), "lost follow-up: given up, link stays");
  run();
  expect(sent.size() > MIDEA_OFS_DATA && sent[MIDEA_OFS_DATA] == 0x41, "lost follow-up: status polls go on");
  p.end();

  // The same "more" reply a second time (a late reply to the first send and the reply to the resend) is not the
  // follow-up's answer: the request stays open and is sent again after the timeout.
  askCaps(STATUS);
  feed(CAPS_REPLY_MORE);
  run();
  feed(CAPS_REPLY_MORE);
  run();
  sent.clear();
  fake_ms += 2000;
  run();
  expect(sentIs(CAPS_QUERY), "a repeated first reply does not end the request");
  p.end();

  // The echo of the query (TX wired back to RX) is not an answer either.
  askCaps(STATUS);
  feed(CAPS_QUERY);
  run();
  fake_ms += 2000;
  run();
  expect(sentIs(CAPS_QUERY), "the echoed query does not end the request");
  p.end();

  // After a repeated "more" reply the follow-up's reply still ends the request.
  askCaps(STATUS);
  feed(CAPS_REPLY_MORE);
  run();
  feed(CAPS_REPLY_MORE);
  run();
  feed(CAPS_REPLY_2);
  run();
  sent.clear();
  fake_ms += 2000;
  run();
  expect(p.linkUp() && (sent.empty() || sent[MIDEA_OFS_DATA] != MIDEA_ID_CAPABILITIES), "late follow-up reply");
  p.end();
}

// A mode change without a new set point moves the copied one into the new mode's limits.
static void testModeChangeClamps() {
  AcProtocol &p = mideaProtocol();
  String err;
  ClimateCommand cool;
  cool.mode = CL_COOL;
  const char *cases[][2] = {{STATUS_HEAT16, SET_COOL17}, {STATUS_HEAT31, SET_COOL30}};
  for (auto &c : cases) {
    askCaps(c[0]);
    feed(CAPS_REPLY);
    run();
    fake_ms += 1000;
    expect(p.apply(cool, err), "clamp: mode cool");
    run();
    expect(sentIs(c[1]), "clamp: set point moved into cool 17..30");
    p.end();
  }
}

// A set point accepted before the report and excluded by it is named in "last_error" until a command is accepted.
static void testDroppedTargetReported() {
  AcProtocol &p = mideaProtocol();
  String extras;
  askCaps(STATUS);
  p.extrasJson(extras);
  expect(!strstr(extras.c_str(), "last_error"), "last_error: none at first");
  expect(takes(-1, 16.0f), "last_error: 16 accepted");
  feed(CAPS_REPLY);
  run();
  fake_ms += 1000;
  run(2);
  p.extrasJson(extras);
  expect(!strcmp(extras.c_str(), "{\"eco\":false,\"turbo\":false,\"sleep\":false,\"freeze_protection\":false,"
                                 "\"fahrenheit\":false,\"beeper\":false,"
                                 "\"last_error\":\"set point 16.0 not sent (17.0..30.0)\"}"),
         "last_error: reason shown");
  expect(!takes(-1, 16.0f), "last_error: 16 now refused");
  p.extrasJson(extras);
  expect(strstr(extras.c_str(), "last_error") != nullptr, "last_error: kept after a refusal");
  expect(takes(-1, 20.0f), "last_error: 20 accepted");
  p.extrasJson(extras);
  expect(!strstr(extras.c_str(), "last_error"), "last_error: cleared");
  p.end();
}

// An empty reported pair does not widen the range of dry and fan only; with no usable pair it is 16..30.
static void testUnusablePairs() {
  AcProtocol &p = mideaProtocol();
  askCaps(STATUS);
  feed(CAPS_REPLY_BAD_AUTO);
  run();
  expect(takes(CL_DRY, 17.0f) && takes(CL_DRY, 30.0f), "unusable pair: union of cool and heat");
  expect(!takes(CL_DRY, 16.5f) && !takes(CL_DRY, 30.5f), "unusable pair: not widened");
  expect(takes(CL_AUTO, 16.0f) && takes(CL_AUTO, 30.0f) && !takes(CL_AUTO, 30.5f), "unusable pair: auto default");
  p.end();

  askCaps(STATUS);
  feed(CAPS_REPLY_NONE_USABLE);
  run();
  expect(takes(CL_DRY, 16.0f) && takes(CL_DRY, 30.0f), "no usable pair: default");
  expect(!takes(CL_DRY, 15.5f) && !takes(CL_DRY, 30.5f), "no usable pair: default bounds");
  p.end();
}

// A dropped link takes the whole set command with it: the queued second frame is never sent.
static void testDropClearsSet() {
  AcProtocol &p = mideaProtocol();
  String err;
  ClimateCommand heat;
  heat.mode = CL_HEAT;
  // Turbo in cool, then heat: a set command of two frames, the first one on the wire.
  auto twoFrames = [&]() {
    startWith(STATUS);
    expect(p.applyExtra("turbo", "on", err), "drop: turbo on");
    run();
    feed(REPLY_TURBO);
    run();
    sent.clear();
    expect(p.apply(heat, err), "drop: mode heat");
    fake_ms += 1000;
    run();
    expect(sentIs(SET_TURBO_FIRST), "drop: first frame on the wire");
  };

  // The first frame is given up after its third send.
  twoFrames();
  fake_ms += 2000;
  run();
  fake_ms += 2000;
  run();
  sent.clear();
  fake_ms += 2000;
  run();
  expect(sent.empty() && !p.linkUp(), "drop: given up, second frame not sent");
  run();
  expect(sent.size() > MIDEA_OFS_TYPE && sent[MIDEA_OFS_TYPE] == MIDEA_T_QUERY, "drop: polling goes on");
  sent.clear();
  feed(STATUS);
  run();
  fake_ms += 1000;
  run();
  expect(sent.empty() || sent[MIDEA_OFS_TYPE] != MIDEA_T_CONTROL, "drop: no set frame after the link is back");
  p.end();

  // The link window runs out while the first frame waits (a stalled loop): neither frame is sent again.
  twoFrames();
  fake_ms += 10000;
  run();
  expect(sent.empty() && !p.linkUp(), "drop: silence ends the set command");
  run();
  expect(sent.size() > MIDEA_OFS_TYPE && sent[MIDEA_OFS_TYPE] == MIDEA_T_QUERY, "drop: poll after silence");
  sent.clear();
  // A new command is taken and sent once the unit reports again.
  feed(STATUS);
  run();
  ClimateCommand c;
  c.mode = CL_HEAT;
  c.target = 22.5f;
  c.fan = CF_LOW;
  c.swing = CS_BOTH;
  expect(p.apply(c, err), "drop: new command accepted");
  fake_ms += 1000;
  run();
  expect(sentIs(SET_HEAT), "drop: new command sent");
  p.end();
}

// A field the set frame would not carry is refused by apply(), and a receive-only wiring refuses everything.
static void testRefused() {
  AcProtocol &p = mideaProtocol();
  String err;
  auto noSetFrame = [&]() {
    run(3);
    bool none = sent.empty() || sent[MIDEA_OFS_TYPE] != MIDEA_T_CONTROL;
    sent.clear();
    return none;
  };

  startWith(STATUS_OFF);
  ClimateCommand fan;
  fan.fan = CF_LOW;
  expect(!p.apply(fan, err) && !strcmp(err.c_str(), "no fan speed while off"), "fan refused while off");
  ClimateCommand swing;
  swing.swing = CS_BOTH;
  expect(!p.apply(swing, err) && !strcmp(err.c_str(), "no swing while off"), "swing refused while off");
  expect(noSetFrame(), "nothing queued by a refusal while off");
  ClimateCommand on;
  on.mode = CL_COOL;
  on.fan = CF_LOW;
  expect(p.apply(on, err), "fan with a mode that switches on");
  p.end();

  startWith(STATUS);
  ClimateCommand autoLow;
  autoLow.mode = CL_AUTO;
  autoLow.fan = CF_LOW;
  expect(!p.apply(autoLow, err) && !strcmp(err.c_str(), "fan stays auto in auto mode"), "fan refused in auto");
  expect(noSetFrame(), "the refused command changes nothing");
  ClimateCommand autoAuto;
  autoAuto.mode = CL_AUTO;
  autoAuto.fan = CF_AUTO;
  expect(p.apply(autoAuto, err), "auto fan in auto mode");
  p.end();

  startWith(STATUS);
  expect(p.applyExtra("eco", "on", err), "eco queued");
  expect(!p.apply(fan, err) &&
             !strcmp(err.c_str(), "fan stays auto with eco, turbo, sleep or freeze protection"),
         "fan refused with a preset");
  p.end();

  startWith(STATUS);
  canSend = false;
  expect(!p.apply(on, err) && !strcmp(err.c_str(), "no TX pin"), "command refused without TX");
  expect(!p.applyExtra("eco", "on", err) && !strcmp(err.c_str(), "no TX pin"), "extra refused without TX");
  fake_ms += 3UL * 60UL * 1000UL;
  run(5);
  expect(sent.empty(), "nothing written without TX");
  canSend = true;
  p.end();
}

// The receiver, observed through the frame and byte counters in listen-only mode.
static void testReceiver() {
  AcProtocol &p = mideaProtocol();
  fromAc.clear();
  sent.clear();
  p.setListenOnly(true);
  p.begin();
  uint32_t base = p.trafficCount();
  auto counted = [&]() { uint32_t d = p.trafficCount() - base; base = p.trafficCount(); return d; };
  uint32_t unknownBefore = mideaUnknownFields();

  // Garbage in front of a frame: three junk bytes and one frame.
  feed("00 13 55");
  feed(STATUS);
  run();
  expect(counted() == 4 && p.frameSeen() && p.linkUp(), "garbage before a frame");

  // Length byte 10 or less: start and length are dropped, the next frame is read.
  feed("AA 0A");
  feed(STATUS_OFF);
  run();
  expect(counted() == 3 && p.state().mode == CL_OFF, "LEN <= 10 dropped");

  // A frame split across two reads with a pause below the gap.
  auto st = hx(STATUS);
  fromAc.assign(st.begin(), st.begin() + 17);
  run();
  fake_ms += 50;
  run();
  fromAc.insert(fromAc.end(), st.begin() + 17, st.end());
  run();
  expect(counted() == 1 && p.state().mode == CL_COOL, "split frame");

  // A bad checksum drops that frame; the next one is read.
  auto bad = hx(STATUS);
  bad.back() ^= 0x01;
  fromAc = bad;
  feed(STATUS_OFF);
  run();
  expect(counted() == bad.size() + 1 && p.state().mode == CL_OFF, "resync after a bad checksum");

  // A stray start with a large length, then silence: dropped, so the following reply is not swallowed.
  feed("AA FF 12");
  run();
  fake_ms += 100;
  run();
  expect(counted() == 3, "stalled partial frame dropped");
  feed(STATUS);
  run();
  expect(counted() == 1 && p.state().mode == CL_COOL, "reply after the gap");

  // LEN = 255: the longest frame (256 bytes) is taken, one with a wrong checksum is dropped as a whole.
  uint8_t data[245] = {0};
  uint8_t big[MIDEA_FRAME_MAX];
  size_t n = mideaBuildFrame(big, MIDEA_T_NETWORK_NOTIFY, 0, data, sizeof(data));
  expect(n == 256, "longest frame length");
  fromAc.assign(big, big + n);
  run();
  expect(counted() == 1, "longest frame received");
  big[n - 1] ^= 0x01;
  fromAc.assign(big, big + n);
  feed(STATUS_OFF);
  run();
  expect(counted() == 257 && p.state().mode == CL_OFF, "longest bad frame dropped");

  feed(STATUS_FAN7);
  run();
  expect(mideaUnknownFields() == unknownBefore + 1, "unknown field counted");

  // Silence ends the link.
  fake_ms += 10000;
  expect(!p.linkUp(), "link down after silence");
  run();
  expect(sent.empty(), "receiver test sends nothing");
  p.end();
  p.setListenOnly(false);
}

// freeze_protection, fahrenheit and beeper. Frames from the oracle: a status reply in heat (data byte 2 = 0x88), the
// same with data byte 21 bit 7, and the set frames with data byte 21 = 0x80 (include/Appliance/AirConditioner/
// StatusData.h:133), data byte 10 = 0x04 (StatusData.h:116) and data byte 1 bit 0x40 (StatusData.h:110-113).
static void testMoreSettings() {
  static const char *STATUS_HEAT =
      "AA 23 AC 8F 00 00 00 00 00 03 C0 01 88 50 00 00 00 3C 00 00 00 65 28 00 00 03 00 00 00 00 00 00 00 00 AB 8F";
  static const char *STATUS_FREEZE =
      "AA 23 AC 8F 00 00 00 00 00 03 C0 01 88 50 00 00 00 3C 00 00 00 65 28 00 00 03 00 00 00 00 00 80 00 00 C9 F1";
  // A preset runs with fan auto (AirConditioner.cpp:63-67): data byte 3 goes from 0x50 to 102 = 0x66
  // (StatusData.h:28).
  static const char *SET_FREEZE =
      "AA 23 AC 8F 00 00 00 00 00 02 40 03 88 66 00 00 00 3C 00 00 00 00 00 00 00 00 00 00 00 00 00 80 00 00 84 2F";
  static const char *SET_FAHRENHEIT =
      "AA 23 AC 8F 00 00 00 00 00 02 40 03 48 50 00 00 00 3C 00 00 04 00 00 00 00 00 00 00 00 00 00 00 00 00 99 EC";
  static const char *SET_FAHRENHEIT_BEEP =
      "AA 23 AC 8F 00 00 00 00 00 02 40 43 48 50 00 00 00 3C 00 00 04 00 00 00 00 00 00 00 00 00 00 00 00 00 76 CF";
  AcProtocol &p = mideaProtocol();
  String err, ex;
  ExtraInfo info;
  for (const char *k : {"freeze_protection", "fahrenheit", "beeper"})
    expect(p.extraInfo(k, info) && info.kind == EX_BOOL && info.available, k);

  startWith(STATUS);  // cool
  expect(!p.applyExtra("freeze_protection", "on", err), "no freeze protection in cool");
  expect(!p.applyExtra("fahrenheit", "maybe", err), "bad switch value");
  expect(p.applyExtra("fahrenheit", "on", err), "fahrenheit on");
  run();
  expect(sentIs(SET_FAHRENHEIT), "fahrenheit set frame");
  p.end();

  startWith(STATUS);
  // The first status leaves the capability request queued (B5 01 11, StatusData.h:161-164, queued as in
  // AirConditioner.cpp:147-151). It is sent and answered first, so that the line is free for the beeper checks.
  run();
  expect(sentIs(CAPS_QUERY), "capability request after the first status");
  feed(CAPS_REPLY);
  run();
  fake_ms += 1000;
  expect(p.applyExtra("beeper", "on", err), "beeper on");
  run();
  expect(sent.empty(), "the beeper sends nothing by itself");
  expect(p.applyExtra("fahrenheit", "on", err), "fahrenheit with the beeper");
  run();
  expect(sentIs(SET_FAHRENHEIT_BEEP), "set frame asks for the beep");
  p.extrasJson(ex);
  expect(strstr(ex.c_str(), "\"beeper\":true") != nullptr, "beeper reported");
  expect(p.applyExtra("beeper", "off", err), "beeper off");
  p.end();

  startWith(STATUS_HEAT);
  expect(p.applyExtra("freeze_protection", "on", err), "freeze protection in heat");
  run();
  expect(sentIs(SET_FREEZE), "freeze protection set frame");
  p.end();

  startWith(STATUS_FREEZE);
  p.extrasJson(ex);
  expect(strstr(ex.c_str(), "\"freeze_protection\":true") != nullptr, "freeze protection reported");
  p.end();
}

// A queued preset that a later command makes impossible or replaces is reported; the first of two set frames asks for
// no beep (AirConditioner.cpp:91); the Fahrenheit switch says that it is untried.
static void testDroppedPreset() {
  AcProtocol &p = mideaProtocol();
  String err, ex;
  ClimateCommand cool, heat;
  cool.mode = CL_COOL;
  heat.mode = CL_HEAT;
  auto reports = [&](const char *what) {
    p.extrasJson(ex);
    return strstr(ex.c_str(), (std::string("\"last_error\":\"") + what + "\"").c_str()) != nullptr;
  };

  startWith(STATUS);  // cool
  expect(p.applyExtra("turbo", "on", err) && p.applyExtra("eco", "on", err), "turbo, then eco");
  run(2);
  expect(reports("turbo not sent"), "replaced preset");
  p.end();

  startWith(STATUS);
  run();  // the capability request
  feed(CAPS_REPLY);
  run();
  fake_ms += 1000;
  sent.clear();
  expect(p.applyExtra("beeper", "on", err) && p.apply(heat, err) && p.applyExtra("turbo", "on", err),
         "mode change with a preset and the beeper");
  run();
  // Data byte 1 bit 0x40 is the beeper (StatusData.h:110-113).
  expect(sent.size() > MIDEA_OFS_DATA + 1 && !(sent[MIDEA_OFS_DATA + 1] & 0x40), "no beep in the first frame");
  p.applyExtra("beeper", "off", err);
  sent.clear();
  p.end();

  startWith(STATUS);
  expect(p.apply(heat, err), "heat");
  run(2);
  p.end();
  startWith(STATUS);
  expect(p.apply(heat, err) && p.applyExtra("freeze_protection", "on", err) && p.apply(cool, err),
         "freeze protection, then cool");
  run(2);
  expect(reports("freeze_protection not sent"), "preset dropped by the mode");
  p.end();

  ExtraInfo info;
  expect(p.extraInfo("fahrenheit", info) && info.help, "fahrenheit help");
  expect(p.extraInfo("beeper", info) && !info.help, "no help for the beeper");
}

int main() {
  testFrames();
  testDriver();
  testStoredMode();
  testInFlight();
  testTargetRange();
  testCapabilityFrames();
  testCapabilities();
  testCapabilityRequest();
  testCapabilityFollowUpLost();
  testModeChangeClamps();
  testDroppedTargetReported();
  testUnusablePairs();
  testDropClearsSet();
  testRefused();
  testReceiver();
  testMoreSettings();
  testDroppedPreset();  // last: the query message id grows over the whole run
  printf("midea: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
