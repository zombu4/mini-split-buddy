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
// The source contains no captured example frame, so these are oracle vectors. The property frames (B0 / B1) are not in
// that source: their vectors are the frames captured from a MRCOOL unit on 2026-12-27.
// Build and run: sh test/native/run.sh
#include "acuart.h"
#include "api_core.h"
#include "cleansched.h"
#include "proto/midea_frame.h"
#include "proto/proto_midea.h"
#include "pairs.h"
#include "tpl_dump.h"
#include <ESP8266WiFi.h>
#include <utility>
#include <vector>

// The registry creates one module at a time; this file tests one and keeps it.
static AcProtocol &mideaProtocol() {
  static AcProtocol *module = mideaModule.create();
  return *module;
}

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

  // Short replies, built here as input: data bytes 0..10, message id and check byte carry no temperature bytes.
  uint8_t shortData[13] = {0xC0, 0x01, 0x48, 0x50, 0, 0, 0, 0x3C, 0, 0, 0, 0x65, 0};
  shortData[12] = mideaCrc8(shortData, 12);
  n = mideaBuildFrame(f, MIDEA_T_QUERY, 0, shortData, sizeof(shortData));
  expect(mideaDecodeStatus(f, n, st), "short status decoded");
  expect(st.mode == CL_COOL && st.target == 24.0f, "short status: mode and target");
  expect(std::isnan(st.room) && std::isnan(st.outdoor), "short status: no temperatures");
  shortData[11] = mideaCrc8(shortData, 11);  // byte 10 gone: its place holds the message id
  n = mideaBuildFrame(f, MIDEA_T_QUERY, 0, shortData, 12);
  expect(!mideaDecodeStatus(f, n, st), "reply without byte 10 is not a status");

  // The no-value byte 0xFF (midea_frame.cpp temperature()), built here as input from STATUS with tenths 7 in both
  // nibbles of byte 15: indoor (byte 11), outdoor (byte 12) and both. The other reading stays as it was.
  for (int which = 1; which <= 3; which++) {
    uint8_t d[23];
    memcpy(d, s.data() + MIDEA_OFS_DATA, sizeof(d));
    if (which & 1) d[11] = 0xFF;
    if (which & 2) d[12] = 0xFF;
    d[15] = 0x77;
    d[22] = mideaCrc8(d, 22);
    n = mideaBuildFrame(f, MIDEA_T_QUERY, 0, d, sizeof(d));
    expect(mideaDecodeStatus(f, n, st), "no-value byte: status decoded");
    expect((which & 1) ? std::isnan(st.room) : near(st.room, 25.7f), "no-value byte: indoor");
    expect((which & 2) ? std::isnan(st.outdoor) : near(st.outdoor, -5.7f), "no-value byte: outdoor");
  }
  // The MRCOOL case: outdoor byte 0xFF showed 102.5; the state document says null.
  {
    uint8_t d[23];
    memcpy(d, off.data() + MIDEA_OFS_DATA, sizeof(d));
    d[12] = 0xFF;
    d[22] = mideaCrc8(d, 22);
    n = mideaBuildFrame(f, MIDEA_T_QUERY, 0, d, sizeof(d));
    ClimateState c;
    expect(mideaDecodeStatus(f, n, c) && c.mode == CL_OFF && std::isnan(c.outdoor), "MRCOOL: no outdoor reading");
    const std::string j = apiClimateJson("Midea", true, &c, "", 1, 0);
    expect(j.find("\"outdoor\":null") != std::string::npos && j.find("\"room\":25.3") != std::string::npos,
           "MRCOOL: outdoor null in the state document");
  }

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
  expect(p.caps() & CAP_SELF_CLEAN, "a reported active clean: self clean offered");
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
  // M6: the unit's report ruled it out, no command did: named as failed, not as replaced, and last_error says why.
  String ex;
  p.extrasJson(ex);
  expect(p.failedKeys() == keyBit(AK_TARGET) && !p.replacedKeys() && strstr(ex.c_str(), "not sent"), "M6: named");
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
  expect(p.replacedKeys() == keyBit(AK_TURBO) && p.failedKeys() == keyBit(AK_TURBO), "replaced preset");
  run(2);
  expect(!reports("turbo not sent") && p.replacedKeys() == keyBit(AK_TURBO), "replaced preset: no last_error");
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
  expect(p.replacedKeys() == keyBit(AK_FREEZE_PROTECTION) && !reports("freeze_protection not sent"),
         "preset dropped by the mode");
  p.end();

  ExtraInfo info;
  expect(p.extraInfo("fahrenheit", info) && info.help, "fahrenheit help");
  expect(p.extraInfo("beeper", info) && !info.help, "no help for the beeper");
}

// ---- Property frames (B0 / B1). Vectors: MRCOOL capture 2026-12-27 (the owner's unit, through the TCP bridge).
static const char *CAP_B5_1 =
    "AA3DAC00000000000203B50A12020101180001001402010115020101160201001A020101100201011F020100250207203C203C203C00400001000100C83A";
static const char *CAP_B5_2 =
    "AA2FAC00000000000203B5081E0201011302010122020100190201003900010142000101090001010A00010100008BC8";
static const char *CAP_B1_CLEAN_OFF =
    "AA13AC00000000000203B101390000010000C090";
static const char *CAP_B1_BREEZE_OFF =
    "AA13AC00000000000203B10142000001010064E2";
static const char *CAP_B1_ANGLES =
    "AA18AC00000000000203B10209000001000A0000010000C8A7";
// The self clean start as sent to the unit, and its answer.
static const char *CAP_B0_START =
    "AA16ACBA000000000002B002390001011A00010021E772";
static const char *CAP_B0_ACK =
    "AA18AC00000000000202B00239000001011A00000100003FF1";

typedef std::vector<uint8_t> Bytes;
// A frame of the unit: data, then its CRC-8.
static Bytes unitFrame(uint8_t type, Bytes data) {
  data.push_back(mideaCrc8(data.data(), data.size()));
  Bytes f(MIDEA_FRAME_MAX);
  f.resize(mideaBuildFrame(f.data(), type, 0, data.data(), data.size()));
  return f;
}
static void feedBytes(const Bytes &f) {
  fromAc.insert(fromAc.end(), f.begin(), f.end());
  run();
}

static void testPropertyFrames() {
  uint8_t f[MIDEA_FRAME_MAX];
  const MideaProp start[] = {{MIDEA_PROP_SELF_CLEAN, 1, {1}}, {MIDEA_PROP_BUZZER, 1, {0}}};
  size_t n = mideaBuildPropertySet(f, 0x21, 0, start, 2);
  expect(bytesAre(f, n, CAP_B0_START), "property set: the captured self clean start");
  MideaProp six[6] = {};
  for (MideaProp &one : six) one.len = 1;
  expect(mideaBuildPropertySet(f, 0, 0, six, 5) != 0 && mideaBuildPropertySet(f, 0, 0, six, 6) == 0,
         "property set: at most five");
  n = mideaBuildPropertyQuery(f, 7, 0, MIDEA_PROP_ANION);
  const uint8_t query[] = {0xB1, 0x01, 0x1E, 0x02, 0x07};
  expect(n == 17 && mideaFrameValid(f, n) && f[MIDEA_OFS_TYPE] == MIDEA_T_QUERY &&
             !memcmp(f + MIDEA_OFS_DATA, query, 5) && f[15] == mideaCrc8(query, 5),
         "property query layout");

  MideaCaps caps = {};
  bool more = false;
  auto a = hx(CAP_B5_1), b = hx(CAP_B5_2);
  expect(mideaParseCapabilities(a.data(), a.size(), caps, more) && more, "captured first capability reply: more");
  expect(caps.temperatures && caps.cool.min == 16.0f && caps.heat.max == 30.0f, "captured limits 16..30");
  expect(!caps.activeClean && !caps.breezeAway && !caps.anion && !caps.swingAngleV && !caps.swingAngleH,
         "first reply has none of the properties");
  expect(mideaParseCapabilities(b.data(), b.size(), caps, more) && !more, "captured second capability reply");
  expect(caps.activeClean && caps.breezeAway && caps.anion && caps.swingAngleV && caps.swingAngleH,
         "captured reply: all five functions");

  MideaPropEntry e[5];
  size_t count = 0;
  uint8_t kind = 0;
  auto parse = [&](const Bytes &v) { return mideaParsePropertyReply(v.data(), v.size(), e, 5, count, kind); };
  expect(parse(hx(CAP_B1_CLEAN_OFF)) && kind == 0xB1 && count == 1 && e[0].id == 0x39 && !e[0].result &&
             e[0].len == 1 && e[0].value == 0, "B1 self clean off");
  expect(parse(hx(CAP_B1_BREEZE_OFF)) && count == 1 && e[0].id == 0x42 && e[0].value == 1, "B1 breeze away off");
  expect(parse(hx(CAP_B1_ANGLES)) && count == 2 && e[0].id == 0x09 && e[1].id == 0x0A && !e[0].value && !e[1].value,
         "B1 swing angles");
  expect(parse(hx(CAP_B0_ACK)) && kind == 0xB0 && count == 2 && e[0].id == 0x39 && !e[0].result && e[0].value == 1 &&
             e[1].id == 0x1A, "B0 ack of the start");
  expect(parse(unitFrame(2, {0xB0, 1, 0x39, 0, 0x11, 1, 0, 0})) && (e[0].result & MIDEA_PROP_REFUSED), "refused entry");
  expect(parse(unitFrame(3, {0xB1, 2, 0x1E, 2, 0, 0, 0x39, 0, 0, 1, 1, 0})) && count == 2 && e[0].len == 0 &&
             e[1].value == 1, "length 0 entry");
  expect(parse(unitFrame(3, {0xB1, 1, 0x39, 0, 0, 9, 1, 0})) && count == 0, "overlong entry ignored");
  expect(parse(unitFrame(3, {0xB1, 200, 0x39, 0, 0, 1, 1, 0})) && count == 1, "count bounded by the data");
  expect(parse(unitFrame(3, {0xB1, 0, 0})) && count == 0, "no entries");
  Bytes bad = hx(CAP_B1_ANGLES);
  bad[bad.size() - 2] ^= 0x01;  // the data CRC; the checksum is then made right again
  uint8_t sum = 0;
  for (size_t i = 1; i + 1 < bad.size(); i++) sum -= bad[i];
  bad.back() = sum;
  expect(mideaFrameValid(bad.data(), bad.size()) && !parse(bad), "bad data CRC refused");
  expect(!parse(hx(STATUS)) && !parse(b), "status and capability replies are not property replies");
}

// A simulated unit that answers what the module sends.
struct Unit {
  bool power = true;
  uint8_t modeByte = 0x48;  // status data byte 2: cool, 24 C
  uint8_t byte9 = 0;        // status data byte 9: ionizer
  uint8_t clean = 0, breeze = 1, angleV = 0, angleH = 0;
  // The further controls (25.3): fresh air is power and speed, iECO number and switch.
  uint8_t freshPower = 0, freshSpeed = 40, jet = 0, silent = 0, iecoNumber = 1, ieco = 0, gear = 100;
  bool groups = true;  // answers the group queries
  Bytes status() const {
    return unitFrame(3, {0xC0, static_cast<uint8_t>(power ? 1 : 0), modeByte, 0x50, 0, 0, 0, 0x3C, 0, byte9, 0, 0x65,
                         0x28, 0, 0, 0x03, 0, 0, 0, 0, 0, 0, 0, 0});
  }
  uint8_t *value(uint16_t id) {
    return id == 0x39 ? &clean : id == 0x42 ? &breeze : id == 0x09 ? &angleV : id == 0x0A ? &angleH
           : id == 0x67 ? &jet : id == 0xCD ? &silent : id == 0x48 ? &gear : nullptr;
  }
  // The value bytes a reply names for id.
  Bytes reading(uint16_t id) {
    if (id == 0x4B) return {freshPower, freshSpeed, 20};
    if (id == 0xE3) return {iecoNumber, ieco};
    return {*value(id)};
  }
  // Take the value bytes v of a write of id.
  void take(uint16_t id, const uint8_t *v) {
    if (id == 0x4B) {
      freshPower = v[0];
      freshSpeed = v[1];
    } else if (id == 0xE3) {
      iecoNumber = v[1];
      ieco = v[2];
    } else if (uint8_t *at = value(id)) {
      *at = v[0];
    }
  }
};
static Unit unit;

// The frame the module sends next (one per 1000 ms period); empty if it sends none.
static Bytes step() {
  sent.clear();
  fake_ms += 1000;
  run(2);
  Bytes f = sent;
  sent.clear();
  return f;
}
// A status query is 41 81, a group query 41 21 01 4X.
static bool isStatus(const Bytes &f) {
  return f.size() > MIDEA_OFS_DATA + 1 && f[MIDEA_OFS_DATA] == 0x41 && f[MIDEA_OFS_DATA + 1] == 0x81;
}
static bool isGroup(const Bytes &f, uint8_t g) {
  return f.size() > MIDEA_OFS_DATA + 3 && f[MIDEA_OFS_DATA] == 0x41 && f[MIDEA_OFS_DATA + 1] == 0x21 &&
         f[MIDEA_OFS_DATA + 3] == (0x40 | g);
}
static bool isAnyGroup(const Bytes &f) { return isGroup(f, 1) || isGroup(f, 2) || isGroup(f, 5) || isGroup(f, 7); }
// The MRCOOL's replies to the group queries (measured on an MRCOOL unit, 2026-12-28), heat mode, outdoor unit idle.
static const char *G1_RX =
    "AA 20 AC 00 00 00 00 00 02 03 C1 21 01 41 00 00 00 01 F7 03 54 56 5D 50 25 00 00 00 00 00 20 E4 90";
static const char *G2_RX =
    "AA 20 AC 00 00 00 00 00 02 03 C1 21 01 42 69 69 00 00 00 00 00 00 40 01 00 00 00 00 00 00 21 78 5E";
static const char *G5_RX =
    "AA 20 AC 00 00 00 00 00 02 03 C1 21 01 45 00 53 D4 D3 00 00 00 00 00 00 9F 5A 00 CD 48 00 23 A5 37";
static const char *G7_RX =
    "AA 20 AC 00 00 00 00 00 02 03 C1 21 01 47 00 FE 03 00 00 00 05 00 00 00 00 00 00 00 00 00 24 29 B2";
static bool isRead(const Bytes &f, uint16_t id) {
  return f.size() > 14 && f[MIDEA_OFS_DATA] == 0xB1 && (f[12] | (f[13] << 8)) == id;
}
static bool isWrite(const Bytes &f) { return f.size() > 12 && f[MIDEA_OFS_DATA] == 0xB0; }
static bool isSet(const Bytes &f) { return f.size() > 12 && f[MIDEA_OFS_DATA] == 0x40; }
// The entries of a B0 frame as "id=value ..." in hex, the bytes of a longer value separated by dots.
static std::string writes(const Bytes &f) {
  std::string s;
  if (!isWrite(f)) return s;
  for (size_t i = 0, at = 12; i < f[11]; i++, at += 3 + f[at + 2]) {
    char b[16];
    snprintf(b, sizeof(b), "%s%X", i ? " " : "", f[at] | (f[at + 1] << 8));
    s += b;
    for (size_t k = 0; k < f[at + 2]; k++) {
      snprintf(b, sizeof(b), "%c%X", k ? '.' : '=', f[at + 3 + k]);
      s += b;
    }
  }
  return s;
}
// The unit's answer to a frame of the module.
static void answer(const Bytes &f) {
  if (isStatus(f)) feedBytes(unit.status());
  else if (isAnyGroup(f)) {
    if (unit.groups) feedBytes(hx(isGroup(f, 1) ? G1_RX : isGroup(f, 2) ? G2_RX : isGroup(f, 5) ? G5_RX : G7_RX));
  } else if (isSet(f)) {
    unit.power = f[MIDEA_OFS_DATA + 1] & 1;
    unit.modeByte = f[MIDEA_OFS_DATA + 2];
    unit.byte9 = f[MIDEA_OFS_DATA + 9] & 0x20;
    Bytes s = unit.status();
    feedBytes(unitFrame(2, Bytes(s.begin() + 10, s.end() - 2)));
  } else if (f.size() > 14 && f[MIDEA_OFS_DATA] == 0xB1) {
    const uint16_t id = static_cast<uint16_t>(f[12] | (f[13] << 8));
    const Bytes v = unit.reading(id);
    Bytes d = {0xB1, 1, f[12], f[13], 0, static_cast<uint8_t>(v.size())};
    d.insert(d.end(), v.begin(), v.end());
    d.push_back(0);
    feedBytes(unitFrame(3, d));
  } else if (isWrite(f)) {
    Bytes d = {0xB0, f[11]};
    for (size_t i = 0, at = 12; i < f[11]; i++, at += 3 + f[at + 2]) {
      const uint16_t id = static_cast<uint16_t>(f[at] | (f[at + 1] << 8));
      unit.take(id, &f[at + 3]);
      if (id == 0x39) unit.power = false;  // MRCOOL capture 2026-12-27: the start switches the unit off
      const Bytes v = id == 0x1A ? Bytes{f[at + 3]} : unit.reading(id);
      d.insert(d.end(), {f[at], f[at + 1], 0, static_cast<uint8_t>(v.size())});
      d.insert(d.end(), v.begin(), v.end());
    }
    d.push_back(0);
    feedBytes(unitFrame(2, d));
  }
}
static void serve(int n) {
  for (int i = 0; i < n; i++) answer(step());
}
// The next frame that is not a status poll, a group query or the two-minute network notify, answering those; empty if
// none comes.
static Bytes next() {
  for (int i = 0; i < 40; i++) {
    Bytes f = step();
    const bool notify = f.size() > MIDEA_OFS_TYPE && f[MIDEA_OFS_TYPE] == MIDEA_T_NETWORK_NOTIFY;
    if (!f.empty() && !isStatus(f) && !isAnyGroup(f) && !notify) return f;
    answer(f);
  }
  return Bytes();
}
static std::string extras() {
  String x;
  mideaProtocol().extrasJson(x);
  return x.c_str();
}
static bool has(const std::string &part) { return extras().find(part) != std::string::npos; }

// A fresh module whose unit has answered the status and both captured capability replies.
static void bringUp() {
  mideaProtocol().begin();
  fromAc.clear();
  run();  // notify
  Bytes f = step();
  answer(f);  // status
  f = step();
  expect(f.size() > 10 && f[10] == 0xB5, "bring up: capability request");
  feed(CAP_B5_1);
  run();
  sent.clear();
  feed(CAP_B5_2);
  run();
  sent.clear();
}
// And whose properties have all been read.
static void bringUpRead(bool power) {
  unit = Unit();
  unit.power = power;
  bringUp();
  serve(9);
}

static void testPropertyReading() {
  AcProtocol &p = mideaProtocol();
  String err;
  unit = Unit();
  p.begin();
  expect(!(p.caps() & CAP_SELF_CLEAN) && !p.discoveryReady(), "nothing known at the start");
  expect(!p.startSelfClean(err) && !strcmp(err.c_str(), "not supported"), "no self clean before the capabilities");
  p.end();

  bringUp();
  expect(p.caps() & CAP_SELF_CLEAN, "captured capabilities: self clean offered");
  expect(!p.discoveryReady() && !has("self_clean") && !has("breeze_away") && !has("swing_angle"),
         "values left out until read");
  expect(has("\"ionizer\":false"), "ionizer is in the status");
  const uint16_t order[] = {0x39, 0x42, 0x09, 0x0A};
  for (uint16_t id : order) {
    Bytes f = step();
    expect(isRead(f, id), "first reads: self clean first, one id each");
    answer(f);
    f = step();
    expect(isStatus(f), "a status poll between two reads");
    answer(f);
  }
  expect(p.discoveryReady(), "all read: discovery may go");
  expect(has("\"self_clean\":false,\"breeze_away\":false,\"ionizer\":false,\"swing_angle_v\":0,\"swing_angle_h\":0}"),
         "extras of the unit's functions, angles as numbers");
  // Routine reads: one in place of a request after five status polls, in turn.
  int polls = 1;  // the one above
  for (int id : {0x39, 0x42, 0x09, 0x0A, -1, -2, -5, -7, 0x39}) {  // a negative value is a group
    Bytes f = step();
    while (isStatus(f) && polls < 8) { answer(f); polls++; f = step(); }
    expect(polls == 5 && (id < 0 ? isGroup(f, static_cast<uint8_t>(-id)) : isRead(f, id)),
           "every fifth poll one read or group query, in turn");
    answer(f);
    polls = 0;
  }
  // While 0x0039 reads nonzero, every property slot asks for it.
  unit.clean = 1;
  unit.power = false;
  for (int i = 0; i < 4; i++) answer(next());
  expect(has("\"self_clean\":true"), "cleaning seen");
  for (int i = 0; i < 3; i++) {
    Bytes f = next();
    expect(isRead(f, 0x39), "while cleaning only self clean is read");
    answer(f);
  }
  p.end();
}

static void testSelfClean() {
  AcProtocol &p = mideaProtocol();
  String err;
  ClimateCommand on, offCmd, warm;
  on.mode = CL_COOL;
  offCmd.mode = CL_OFF;
  warm.target = 22.0f;

  // A running unit takes the start too (MRCOOL capture 2026-12-27).
  bringUpRead(true);
  expect(p.startSelfClean(err), "queued while on");
  expect(writes(next()) == "39=1 1A=0", "and sent to the running unit");
  p.end();

  // Any command accepted before the frame goes out takes its place.
  bringUpRead(true);
  expect(p.startSelfClean(err) && p.apply(warm, err) && p.selfCleanOutcome() == CSEND_PENDING, "set point goes first");
  expect(isSet(next()), "set frame");
  p.end();
  bringUpRead(true);
  expect(p.startSelfClean(err) && p.applyExtra("swing_angle_v", "25", err), "start and a property");
  expect(writes(next()) == "9=19 1A=0", "the property first");
  expect(p.selfCleanOutcome() == CSEND_PENDING, "the start waits");
  p.end();
  bringUpRead(true);
  ClimateCommand dry;
  dry.mode = CL_DRY;
  expect(p.startSelfClean(err) && p.apply(dry, err) && p.selfCleanOutcome() == CSEND_REPLACED, "another mode replaces");
  p.end();

  bringUpRead(false);
  expect(p.startSelfClean(err) && p.selfCleanOutcome() == CSEND_PENDING, "queued while off");
  expect(!p.startSelfClean(err) && !strcmp(err.c_str(), "self clean already queued"), "not twice");
  Bytes f = next();
  expect(writes(f) == "39=1 1A=0" && f[MIDEA_OFS_TYPE] == MIDEA_T_CONTROL, "start frame with the buzzer off");
  expect(p.selfCleanOutcome() == CSEND_PENDING, "pending until the reply");
  // Neither the frame's own echo nor a late status ends it.
  feedBytes(f);
  Bytes s = unit.status();
  feedBytes(unitFrame(2, Bytes(s.begin() + 10, s.end() - 2)));
  expect(p.selfCleanOutcome() == CSEND_PENDING, "echo and a late status are not the answer");
  expect(!p.startSelfClean(err), "not twice while on the wire");
  unit.clean = 1;
  feed(CAP_B0_ACK);
  run();
  expect(p.selfCleanOutcome() == CSEND_SENT && has("\"self_clean\":true"), "acknowledged: sent and running");
  f = step();
  expect(isRead(f, 0x39), "self clean read right after the start");
  feedBytes(unitFrame(3, {0xB1, 1, 0x39, 0, 0, 1, 0, 0}));
  expect(has("\"self_clean\":true"), "one contradicting read after the write is ignored");
  expect(!p.startSelfClean(err) && !strcmp(err.c_str(), "already cleaning"), "refused while cleaning");
  const char *only = "cleaning: only power on is accepted";
  expect(!p.apply(warm, err) && !strcmp(err.c_str(), only), "set point refused while cleaning");
  expect(!p.apply(offCmd, err) && !strcmp(err.c_str(), only), "off refused while cleaning");
  for (const char *k : {"eco", "fahrenheit", "beeper", "ionizer", "breeze_away", "swing_angle_v"})
    expect(!p.applyExtra(k, "1", err) && !strcmp(err.c_str(), only), "extra refused while cleaning");
  answer(step());  // status
  f = step();
  expect(isRead(f, 0x39), "asked again");
  answer(f);
  expect(p.apply(on, err), "power on accepted while cleaning");
  unit.clean = 0;
  f = step();
  expect(isSet(f), "the power on goes out");
  answer(f);
  f = next();
  expect(isRead(f, 0x39), "then self clean is read");
  answer(f);
  expect(has("\"self_clean\":false") && p.apply(warm, err), "no longer cleaning");
  p.end();

  // Refused by the unit.
  bringUpRead(false);
  expect(p.startSelfClean(err), "queued");
  next();
  feedBytes(unitFrame(2, {0xB0, 1, 0x39, 0, 0x11, 1, 0, 0}));
  expect(p.selfCleanOutcome() == CSEND_REFUSED && has("\"last_error\":\"unit refused self_clean\""), "refused");
  p.end();

  // No answer: the frame went out. One send, the link stays, 0x0039 is read.
  bringUpRead(false);
  expect(p.startSelfClean(err), "queued");
  expect(isWrite(next()), "start sent");
  fake_ms += 1000;
  f = step();
  expect(p.selfCleanOutcome() == CSEND_SENT && p.linkUp(), "unanswered: sent, link up");
  expect(isRead(f, 0x39), "never resent; self clean is read");
  p.end();

  // Switched on by someone else between queue and send: the start still goes, the unit takes it from on.
  bringUpRead(false);
  answer(step());
  expect(p.startSelfClean(err), "queued");
  sent.clear();
  fake_ms += 1000;
  run();  // the turn is given
  unit.power = true;
  feedBytes(unit.status());
  run(2);
  expect(writes(sent) == "39=1 1A=0", "unit on at send time: sent");
  sent.clear();
  p.end();

  // A power on after the queued start replaces it.
  bringUpRead(false);
  expect(p.startSelfClean(err) && p.apply(on, err), "start, then power on");
  expect(p.selfCleanOutcome() == CSEND_REPLACED, "replaced by the command");
  for (int i = 0; i < 6; i++) {
    f = step();
    expect(!isWrite(f), "no start after the power on");
    answer(f);
  }
  p.end();

  // A set frame goes first.
  bringUpRead(false);
  expect(p.startSelfClean(err) && p.applyExtra("fahrenheit", "on", err), "start and a set command");
  f = step();
  expect(isSet(f), "set frame first");
  answer(f);
  expect(writes(next()) == "39=1 1A=0", "then the start");
  p.end();

  // Right after the capabilities 0x0039 is asked before a start goes out.
  unit = Unit();
  unit.power = false;
  bringUp();
  expect(p.startSelfClean(err), "queued before the first read");
  f = step();
  expect(isRead(f, 0x39), "read first");
  answer(f);
  expect(writes(next()) == "39=1 1A=0", "then start");
  p.end();

  // ... and a unit found cleaning gets no start.
  unit = Unit();
  unit.power = false;
  unit.clean = 1;
  bringUp();
  expect(p.startSelfClean(err), "queued before the first read");
  serve(8);
  expect(p.selfCleanOutcome() == CSEND_RUNNING, "already cleaning: not sent");
  p.end();

  // The beeper setting is the buzzer of a write.
  bringUpRead(false);
  expect(p.applyExtra("beeper", "on", err) && p.startSelfClean(err), "beeper and start");
  expect(writes(next()) == "39=1 1A=1", "buzzer on");
  p.applyExtra("beeper", "off", err);
  p.end();

  // Ways a queued or waiting start ends.
  bringUpRead(false);
  expect(p.startSelfClean(err), "queued");
  p.setListenOnly(true);
  expect(p.selfCleanOutcome() == CSEND_SILENCED, "listen only drops it");
  p.setListenOnly(false);
  p.end();
  bringUpRead(false);
  expect(p.startSelfClean(err), "queued");
  p.setPaused(true);
  expect(p.selfCleanOutcome() == CSEND_SILENCED, "the bridge drops it");
  expect(!p.startSelfClean(err) && !strcmp(err.c_str(), "TCP bridge connected"), "refused with the bridge");
  p.setPaused(false);
  p.end();
  bringUpRead(false);
  expect(p.startSelfClean(err), "queued");
  p.end();
  expect(p.selfCleanOutcome() == CSEND_NO_LINK, "module stopped");
  bringUpRead(false);
  expect(p.startSelfClean(err), "queued");
  fake_ms += 10000;
  run();
  expect(p.selfCleanOutcome() == CSEND_NO_LINK && !has("self_clean"), "link lost: dropped, values forgotten");
  p.end();
  bringUpRead(false);
  expect(p.startSelfClean(err), "queued");
  expect(isWrite(next()), "on the wire");
  fake_ms += 10000;
  run();
  expect(p.selfCleanOutcome() == CSEND_SENT, "link lost after the frame: sent");
  p.end();
}

// "clean_start" as a command: capability, the frame byte for byte, the reading, the refusals.
static void testCleanStartCommand() {
  AcProtocol &p = mideaProtocol();
  String err;
  std::vector<JsonField> in;
  std::string why;
  ApiCommand c;
  expect(apiParseObject("{\"clean_start\":true}", in, why) && apiParseCommand(in, p, {}, -1, c, why) && c.cleanStart,
         "clean_start understood");
  unit = Unit();
  p.begin();
  expect(apiCapabilitiesJson(&p, {}).find("\"clean_command\":false") != std::string::npos, "not offered unreported");
  expect(!p.startSelfClean(err) && !strcmp(err.c_str(), "not supported"), "refused without the capability");
  p.end();

  bringUpRead(false);  // from off: the start goes out as it is
  expect(apiCapabilitiesJson(&p, {}).find("\"clean_command\":true") != std::string::npos, "offered");
  expect(has("\"self_clean\":false"), "not running");
  expect(p.startSelfClean(err), "queued while off");
  const Bytes f = next();
  expect(f.size() > 12, "a frame went out");
  const MideaProp start[] = {{MIDEA_PROP_SELF_CLEAN, 1, {1}}, {MIDEA_PROP_BUZZER, 1, {0}}};
  uint8_t want[MIDEA_FRAME_MAX];
  // The message id is the module's running number, the byte before the CRC-8 and the checksum.
  const size_t n = mideaBuildPropertySet(want, f[f.size() - 3], 0, start, 2);
  expect(f == Bytes(want, want + n), "property 0x0039 = 01, byte for byte");
  unit.clean = 1;
  feed(CAP_B0_ACK);
  run();
  expect(p.selfCleanOutcome() == CSEND_SENT && has("\"self_clean\":true") && p.selfCleanRunning() == 1,
         "reported running");
  expect(!p.startSelfClean(err) && !strcmp(err.c_str(), "already cleaning"), "already cleaning");
  p.end();
}

static void testBreezeAndAngles() {
  AcProtocol &p = mideaProtocol();
  String err;
  ExtraInfo info;
  ClimateCommand heat;
  heat.mode = CL_HEAT;

  bringUpRead(true);
  expect(p.applyExtra("breeze_away", "on", err), "breeze away in cool");
  Bytes f = next();
  expect(writes(f) == "42=2 1A=0", "breeze away on is 02");
  answer(f);
  expect(has("\"breeze_away\":true"), "taken from the reply");
  f = step();
  expect(isRead(f, 0x42), "read back at once");
  answer(f);
  expect(p.applyExtra("breeze_away", "off", err), "off");
  f = next();
  expect(writes(f) == "42=1 1A=0", "breeze away off is 01");
  answer(f);
  answer(step());
  expect(has("\"breeze_away\":false"), "off read back");

  expect(!p.applyExtra("swing_angle_v", "33", err) && !p.applyExtra("swing_angle_v", "25x", err) &&
             !p.applyExtra("swing_angle_v", "", err) && !p.applyExtra("swing_angle_v", "10", err), "unlisted angle refused");
  expect(!strcmp(err.c_str(), "bad value (1, 25, 50, 75, 100)"), "the writable angles named");
  expect(!p.applyExtra("swing_angle_v", "0", err) &&
             !strcmp(err.c_str(), "0 is set by the unit; turn swing on and off to return to default"), "vertical 0 refused");
  expect(!p.applyExtra("swing_angle_h", "0", err) && !strcmp(err.c_str(), "0 is set by the unit"), "horizontal 0 refused");
  expect(writes(next()).empty(), "nothing written for a refused angle");
  expect(p.applyExtra("swing_angle_v", "25", err) && p.applyExtra("swing_angle_h", "100", err) &&
             p.applyExtra("swing_angle_v", "75", err), "angles, newest wins");
  f = next();
  expect(writes(f) == "9=4B A=64 1A=0", "one frame for the waiting writes");
  answer(f);
  f = step();
  expect(isRead(f, 0x09), "first read back");
  answer(f);
  answer(step());  // status
  f = step();
  expect(isRead(f, 0x0A), "second read back");
  answer(f);
  expect(has("\"swing_angle_v\":75,\"swing_angle_h\":100"), "angles reported");

  // A refused write names the key; the value is read again.
  expect(p.applyExtra("swing_angle_v", "1", err), "angle 1");
  next();
  feedBytes(unitFrame(2, {0xB0, 1, 0x09, 0, 0x11, 0, 0}));
  expect(has("\"last_error\":\"unit refused swing_angle_v\""), "refused write named");
  expect(isRead(step(), 0x09), "value read again");
  p.end();

  // Replies that do not answer a query.
  bringUpRead(true);
  f = next();
  expect(isRead(f, 0x39), "routine read");
  feedBytes(f);                                                    // echo
  feedBytes(unitFrame(3, {0xB1, 1, 0x42, 0, 0, 1, 2, 0}));         // another id
  feed(CAP_B0_ACK);                                                // a write reply
  run();
  expect(has("\"self_clean\":false") && has("\"breeze_away\":false"), "not taken");
  answer(f);
  answer(step());
  // Count 0: the unit does not have the id.
  f = next();
  expect(isRead(f, 0x42), "next routine read");
  feedBytes(unitFrame(3, {0xB1, 0, 0}));
  expect(!has("breeze_away"), "empty reply: unknown");
  // A query that is not answered gives up alone.
  f = next();
  expect(isRead(f, 0x09), "next routine read");
  fake_ms += 1000;
  f = step();
  expect(isStatus(f) && p.linkUp(), "property timeout keeps the link and the polls");
  p.end();

  // A write that is not answered is sent three times, then reported.
  bringUpRead(true);
  expect(p.applyExtra("swing_angle_h", "50", err), "angle");
  expect(isWrite(next()), "sent");
  for (int i = 0; i < 2; i++) {
    fake_ms += 1000;
    expect(isWrite(step()), "resent");
  }
  fake_ms += 1000;
  f = step();
  expect(p.linkUp() && has("\"last_error\":\"no reply to swing_angle_h\""), "given up, link up");
  expect(isRead(f, 0x0A), "then read");
  p.end();

  // Modes and power.
  bringUpRead(false);
  expect(!p.applyExtra("breeze_away", "on", err), "no breeze away while off");
  expect(!p.applyExtra("swing_angle_v", "25", err) && !strcmp(err.c_str(), "no swing angle while off"), "no angle off");
  p.end();
  unit = Unit();
  unit.modeByte = 0x88;  // heat
  bringUp();
  serve(9);
  expect(!p.applyExtra("breeze_away", "on", err) && !strcmp(err.c_str(), "not allowed in this mode"), "not in heat");
  p.end();
  // A later command changes the mode after the value was accepted: replaced, not sent.
  bringUpRead(true);
  expect(p.applyExtra("breeze_away", "on", err) && p.apply(heat, err), "breeze away, then heat");
  expect(p.replacedKeys() == keyBit(AK_BREEZE_AWAY), "breeze away replaced by the mode");
  f = step();
  expect(isSet(f), "set frame first");
  answer(f);
  for (int i = 0; i < 5; i++) {
    f = step();
    expect(!isWrite(f), "no breeze away in heat");
    answer(f);
  }
  expect(!has("last_error"), "a replacement sets no last_error");
  p.end();
  // The remote changes the mode after the value was accepted: not sent, and no command replaced it.
  auto remoteHeat = [&]() {
    unit.modeByte = 0x88;
    feedBytes(unit.status());
  };
  bringUpRead(true);
  expect(p.applyExtra("breeze_away", "on", err), "breeze away, then the remote");
  remoteHeat();
  for (int i = 0; i < 5; i++) {
    f = step();
    expect(!isWrite(f), "no breeze away in heat from the remote");
    answer(f);
  }
  expect(has("\"last_error\":\"breeze_away not sent\""), "reported");
  expect(p.failedKeys() == keyBit(AK_BREEZE_AWAY) && !p.replacedKeys(), "reported: not replaced");
  p.end();

  // Several properties of one frame: last_error names each of them.
  auto bothAngles = [&]() {
    bringUpRead(true);
    expect(p.applyExtra("swing_angle_v", "25", err) && p.applyExtra("swing_angle_h", "50", err), "both angles");
  };
  bothAngles();
  expect(writes(next()) == "9=19 A=32 1A=0", "both in one frame");
  feedBytes(unitFrame(2, {0xB0, 2, 0x09, 0, 0x11, 0, 0x0A, 0, 0x11, 0, 0}));
  expect(has("\"last_error\":\"unit refused swing_angle_v, swing_angle_h\""), "both refused writes named");
  p.end();
  bothAngles();
  expect(isWrite(next()), "both sent");
  for (int i = 0; i < 2; i++) {
    fake_ms += 1000;
    expect(isWrite(step()), "both resent");
  }
  fake_ms += 1000;
  step();
  expect(has("\"last_error\":\"no reply to swing_angle_v, swing_angle_h\""), "both unanswered named");
  p.end();
  bothAngles();
  ClimateCommand stop;
  stop.mode = CL_OFF;
  expect(p.apply(stop, err), "then off");
  for (int i = 0; i < 6; i++) {
    f = step();
    expect(!isWrite(f), "no angle write once off");
    answer(f);
  }
  expect(p.replacedKeys() == (keyBit(AK_SWING_ANGLE_V) | keyBit(AK_SWING_ANGLE_H)) && !has("last_error"),
         "both replaced by off");
  p.end();
  bothAngles();
  unit.power = false;
  feedBytes(unit.status());
  for (int i = 0; i < 6; i++) {
    f = step();
    expect(!isWrite(f), "no angle write once the remote switched off");
    answer(f);
  }
  expect(has("\"last_error\":\"swing_angle_v, swing_angle_h not sent\""), "both unsent named");
  p.end();

  // One property not sent and another refused or unanswered: last_error keeps both.
  // Breeze away off and an angle, then the remote sets heat: one write that leaves breeze away out.
  auto offAndAngle = [&]() {
    bringUpRead(true);
    expect(p.applyExtra("breeze_away", "off", err) && p.applyExtra("swing_angle_v", "25", err),
           "breeze away off, angle");
    remoteHeat();
    for (int i = 0; i < 4 && !isWrite(f = step()); i++) answer(f);
    expect(writes(f) == "9=19 1A=0", "angle alone");
  };
  offAndAngle();
  feedBytes(unitFrame(2, {0xB0, 1, 0x09, 0, 0x11, 0, 0}));
  expect(has("\"last_error\":\"unit refused swing_angle_v; breeze_away not sent\""), "refused and unsent");
  p.end();
  offAndAngle();
  for (int i = 0; i < 2; i++) {
    fake_ms += 1000;
    expect(isWrite(step()), "angle resent");
  }
  fake_ms += 1000;
  step();
  expect(has("\"last_error\":\"no reply to swing_angle_v; breeze_away not sent\""), "unanswered and unsent");
  p.end();
  // A command accepted while the write is on the wire clears the text: only the new failure is named.
  offAndAngle();
  expect(p.applyExtra("beeper", "on", err), "a command in between");
  feedBytes(unitFrame(2, {0xB0, 1, 0x09, 0, 0x11, 0, 0}));
  expect(has("\"last_error\":\"unit refused swing_angle_v\""), "no old unsent note");
  expect(p.applyExtra("beeper", "off", err), "beeper back off for the later tests");
  p.end();
  // Breeze away on waits behind the angle: left out after the angle was refused, both stay named.
  bringUpRead(true);
  expect(p.applyExtra("breeze_away", "on", err) && p.applyExtra("swing_angle_v", "25", err), "breeze away on, angle");
  remoteHeat();
  for (int i = 0; i < 4 && !isWrite(f = step()); i++) answer(f);
  feedBytes(unitFrame(2, {0xB0, 1, 0x09, 0, 0x11, 0, 0}));
  for (int i = 0; i < 4; i++) answer(step());
  expect(has("\"last_error\":\"unit refused swing_angle_v; breeze_away not sent\""), "held back one named too");
  p.end();

  for (const char *k : {"breeze_away", "ionizer"})
    expect(p.extraInfo(k, info) && info.kind == EX_BOOL && info.available, k);
  for (const char *k : {"swing_angle_v", "swing_angle_h"}) {
    expect(p.extraInfo(k, info) && info.kind == EX_CHOICE && info.available, k);
    const char *values[] = {"1", "25", "50", "75", "100"};
    const char *names[] = {"1 %", "25 %", "50 %", "75 %", "100 %"};
    for (int i = 0; i < 5; i++) expect(!strcmp(info.options[i], values[i]) && !strcmp(info.labels[i], names[i]), k);
    expect(!info.options[5] && !info.labels[5], "five positions");
  }
  expect(p.extraReadOnly("self_clean") && !p.extraInfo("self_clean", info) && !p.extraReadOnly("breeze_away"),
         "self clean is a reading");
}

static void testIonizer() {
  AcProtocol &p = mideaProtocol();
  String err;
  bringUpRead(true);
  expect(p.applyExtra("ionizer", "on", err), "ionizer on");
  Bytes f = step();
  expect(isSet(f) && (f[MIDEA_OFS_DATA + 9] & 0x20) && !(f[MIDEA_OFS_DATA + 10] & 0x04),
         "ionizer alone sends a set frame: data byte 9 bit 0x20, Fahrenheit unchanged");
  answer(f);
  expect(has("\"ionizer\":true,") && has("\"fahrenheit\":false"), "reported from the status");
  expect(p.applyExtra("ionizer", "on", err), "already on");
  f = step();
  expect(!isSet(f), "nothing to send");
  answer(f);
  expect(p.applyExtra("fahrenheit", "on", err), "another setting");
  f = next();
  expect(isSet(f) && (f[MIDEA_OFS_DATA + 9] & 0x20), "other set frames keep the ionizer");
  answer(f);
  expect(p.applyExtra("ionizer", "off", err), "off");
  f = next();
  expect(isSet(f) && !(f[MIDEA_OFS_DATA + 9] & 0x20), "bit cleared");
  p.end();
}

// A unit whose capability reply has none of the functions gets no property frame.
static void testNoProperties() {
  AcProtocol &p = mideaProtocol();
  String err;
  ExtraInfo info;
  startWith(STATUS);
  run();
  feed(CAPS_REPLY_NONE_USABLE);
  run();
  expect(p.discoveryReady(), "answered: discovery may go");
  unit = Unit();
  for (int i = 0; i < 20; i++) {
    Bytes f = step();
    expect(f.size() > 10 && f[10] != 0xB0 && f[10] != 0xB1, "no property frame");
    answer(f);
  }
  for (const char *k : {"breeze_away", "ionizer", "swing_angle_v", "swing_angle_h", "fresh_air", "jet_cool",
                        "outdoor_silent", "ieco", "gear"}) {
    expect(!p.applyExtra(k, "1", err) && !strcmp(err.c_str(), "not supported"), "not supported");
    expect(p.extraInfo(k, info) && !info.available, "not available");
  }
  expect(!has("self_clean") && !has("ionizer") && !has("fresh_air") && !has("gear"), "keys left out");
  p.end();

  // A capability request that is never answered does not hold discovery back for ever.
  startWith(STATUS);
  run();
  expect(!p.discoveryReady(), "waiting for the capabilities");
  for (int i = 0; i < 3; i++) {
    fake_ms += 2000;
    run();
  }
  expect(p.discoveryReady(), "given up: discovery may go");
  p.end();
}

// ---- The further controls. No unit here has them: the replies are built from the
// layouts of the published sources.
// A capability reply with all five; silent and gear are the values of 00CD and 0048, ieco the start value of 00E3.
static Bytes furtherCaps(uint8_t silent, uint8_t gear, uint8_t ieco) {
  return unitFrame(3, {0xB5, 5, 0x4B, 0x00, 1, 1, 0x67, 0x00, 1, 1, 0xCD, 0x00, 1, silent, 0xE3, 0x00, 1, ieco,
                       0x48, 0x00, 1, gear});
}
// A module of the unit as it stands whose capability reply offers them as well, every property read.
static void bringUpFurther(uint8_t silent = 1, uint8_t gear = 1, uint8_t ieco = 1) {
  bringUp();
  feedBytes(furtherCaps(silent, gear, ieco));
  serve(40);
}
// The next write, answering the reads before it; empty if none comes.
static Bytes nextWrite() {
  for (int i = 0; i < 12; i++) {
    Bytes f = next();
    if (f.empty() || isWrite(f)) return f;
    answer(f);
  }
  return Bytes();
}
// Whether a read of id comes; it is left unanswered.
static bool untilRead(uint16_t id) {
  for (int i = 0; i < 40; i++) {
    Bytes f = next();
    if (isRead(f, id)) return true;
    answer(f);
  }
  return false;
}
static std::string options(const char *key) {
  ExtraInfo info;
  if (!mideaProtocol().extraInfo(key, info) || !info.available) return "";
  std::string s;
  for (size_t i = 0; info.options[i]; i++) s += std::string(info.options[i]) + "=" + info.labels[i] + " ";
  return s;
}

static void testFurtherCapabilities() {
  auto parse = [](const Bytes &f) {
    MideaCaps caps = {};
    bool more = false;
    expect(mideaParseCapabilities(f.data(), f.size(), caps, more) && !more, "further caps: parsed");
    return caps;
  };
  // Zeros behind the record: a reply shorter than 14 data bytes is not walked.
  auto one = [&](uint8_t id, uint8_t value) {
    return parse(unitFrame(3, {0xB5, 1, id, 0x00, 1, value, 0, 0, 0, 0, 0, 0, 0, 0}));
  };
  for (int v = 0; v <= 5; v++) {
    const uint8_t x = static_cast<uint8_t>(v);
    expect(one(0x4B, x).freshAir == (v == 1), "fresh air: value 1");
    expect(one(0x67, x).jetCool == (v >= 1 && v <= 4), "jet cool: 1 to 4");
    expect(one(0xCD, x).outdoorSilent == (v >= 1 && v <= 3 ? v : 0), "quiet outdoor: 1, 2, 3, kept");
    expect(one(0x48, x).gear == (v >= 1 && v <= 3 ? v : 0), "gear: 1, 2, 3");
  }
  for (int start = 0; start <= 9; start++) {
    const MideaCaps c = one(0xE3, static_cast<uint8_t>(start));
    const bool cool = start == 1 || start == 3 || start == 8, heat = start == 3 || start == 4 || start == 8;
    expect(c.iecoCool == cool && c.iecoHeat == heat && c.ieco == (cool || heat), "iECO: one byte");
  }
  for (int last = 0; last <= 9; last++) {
    const uint8_t y = static_cast<uint8_t>(last);
    const MideaCaps c = parse(unitFrame(3, {0xB5, 1, 0xE3, 0x00, 2, 0, y, 0, 0, 0, 0, 0, 0, 0, 0}));
    const bool cool = last == 1 || last == 2 || last == 8, heat = last == 2 || last == 3 || last == 8;
    expect(c.iecoCool == cool && c.iecoHeat == heat && c.ieco == (cool || heat), "iECO: the end value");
  }
  // The unit's own replies offer none of them.
  MideaCaps caps = {};
  bool more = false;
  for (const char *reply : {CAP_B5_1, CAP_B5_2}) {
    auto f = hx(reply);
    mideaParseCapabilities(f.data(), f.size(), caps, more);
  }
  expect(!caps.freshAir && !caps.jetCool && !caps.outdoorSilent && !caps.ieco && !caps.gear, "MRCOOL: none");
}

// The MRCOOL: the frames after its two captured capability replies are the ones sent before the further controls
// existed: its four properties once, then in the routine slots those four and the four groups in turn.
static void testCapturedUnitUnchanged() {
  AcProtocol &p = mideaProtocol();
  unit = Unit();
  bringUp();
  std::string sentTokens;
  int tokens = 0;
  for (int i = 0; i < 400 && tokens < 20; i++) {
    Bytes f = step();
    const bool notify = f.size() > MIDEA_OFS_TYPE && f[MIDEA_OFS_TYPE] == MIDEA_T_NETWORK_NOTIFY;
    if (!f.empty() && !isStatus(f) && !notify) {
      char t[8];
      if (isAnyGroup(f)) snprintf(t, sizeof(t), "g%d ", f[MIDEA_OFS_DATA + 3] & 0x0F);
      else if (f.size() > 14 && f[MIDEA_OFS_DATA] == 0xB1) snprintf(t, sizeof(t), "%X ", f[12] | (f[13] << 8));
      else snprintf(t, sizeof(t), "? ");
      sentTokens += t;
      tokens++;
    }
    answer(f);
  }
  expect(sentTokens == "39 42 9 A 39 42 9 A g1 g2 g5 g7 39 42 9 A g1 g2 g5 g7 ", "MRCOOL: the same frames");
  for (const char *k : {"fresh_air", "jet_cool", "outdoor_silent", "ieco", "gear"})
    expect(!has(std::string("\"") + k + "\""), "MRCOOL: no new key");
  p.end();
}

static void testFurtherWrites() {
  AcProtocol &p = mideaProtocol();
  String err;
  unit = Unit();
  bringUpFurther();
  expect(has("\"fresh_air\":0,\"jet_cool\":false,\"outdoor_silent\":false,\"ieco\":false,\"gear\":100"), "all read");
  expect(options("fresh_air") == "0=Off 40=Low 60=Medium 80=High 100=Boost ", "fresh air speeds");
  expect(options("gear") == "100=Off 75=75 50=50 ", "gear: capability 1");

  expect(p.applyExtra("fresh_air", "60", err), "fresh air medium");
  Bytes f = nextWrite();
  expect(writes(f) == "4B=1.3C.FF 1A=0", "power, speed, FF");
  answer(f);
  expect(has("\"fresh_air\":60"), "the speed from the reply");
  // Off goes with the speed last read.
  expect(p.applyExtra("fresh_air", "0", err), "off");
  f = nextWrite();
  expect(writes(f) == "4B=0.3C.FF 1A=0", "off keeps the speed");
  answer(f);
  expect(has("\"fresh_air\":0"), "off");

  expect(p.applyExtra("jet_cool", "on", err), "jet cool");
  f = nextWrite();
  expect(writes(f) == "67=1 1A=0", "one byte");
  answer(f);
  expect(has("\"jet_cool\":true"), "jet on");
  expect(p.applyExtra("outdoor_silent", "on", err), "quiet outdoor");
  f = nextWrite();
  expect(writes(f) == "CD=1 1A=0", "the advertised value 1");
  answer(f);
  expect(p.applyExtra("gear", "50", err), "gear 50");
  f = nextWrite();
  expect(writes(f) == "48=32 1A=0", "the level");
  answer(f);
  expect(has("\"gear\":50"), "gear read");
  expect(!p.applyExtra("gear", "80", err) && !strcmp(err.c_str(), "bad value (100, 75, 50)"), "a level this unit lacks");
  expect(!p.applyExtra("gear", "x", err) && !strcmp(err.c_str(), "bad value"), "no number");
  expect(!p.applyExtra("fresh_air", "30", err) && !strcmp(err.c_str(), "bad value (0, 40, 60, 80, 100)"), "a speed outside the list");
  expect(!p.applyExtra("jet_cool", "2", err) && !strcmp(err.c_str(), "bad value"), "no switch value");

  // iECO: frame 0, the number last read, the switch, ten 00.
  unit.iecoNumber = 3;
  expect(untilRead(0xE3), "iECO read");
  feedBytes(unitFrame(3, {0xB1, 1, 0xE3, 0x00, 0, 2, 3, 0, 0}));
  expect(p.applyExtra("ieco", "on", err), "iECO on");
  f = nextWrite();
  expect(writes(f) == "E3=0.3.1.0.0.0.0.0.0.0.0.0.0 1A=0", "13 bytes with the number read");
  answer(f);
  expect(has("\"ieco\":true"), "iECO on");

  // A value outside the lists is shown as it is.
  unit.freshPower = 1;
  unit.freshSpeed = 30;
  expect(untilRead(0x4B), "fresh air read");
  feedBytes(unitFrame(3, {0xB1, 1, 0x4B, 0x00, 0, 3, 1, 30, 20, 0}));
  expect(has("\"fresh_air\":30"), "speed 30 shown");
  // A short reply that is not refused names no value.
  expect(untilRead(0x4B), "fresh air read again");
  feedBytes(unitFrame(3, {0xB1, 1, 0x4B, 0x00, 0, 1, 1, 0}));
  expect(has("\"fresh_air\":30"), "one byte: the value stays");

  // A refusal counts whatever its length: 0 bytes for a write, 1 byte for a read.
  expect(p.applyExtra("fresh_air", "40", err), "fresh air low");
  nextWrite();
  feedBytes(unitFrame(2, {0xB0, 1, 0x4B, 0x00, 0x11, 0, 0}));
  expect(has("\"last_error\":\"unit refused fresh_air\"") && (p.failedKeys() & keyBit(AK_FRESH_AIR)), "length 0");
  expect(untilRead(0xE3), "iECO read");
  feedBytes(unitFrame(3, {0xB1, 1, 0xE3, 0x00, 0x11, 1, 0, 0}));
  expect(!has("\"ieco\""), "refused read: no control");
  expect(!p.applyExtra("ieco", "on", err) && !strcmp(err.c_str(), "not supported"), "and no command");
  p.end();

  // The value 2 is written as 2; capability 3 has the five levels.
  unit = Unit();
  bringUpFurther(2, 3);
  expect(options("gear") == "100=Off 80=80 60=60 40=40 20=20 1=1 ", "gear: capability 3");
  expect(p.applyExtra("outdoor_silent", "on", err), "quiet on");
  f = nextWrite();
  expect(writes(f) == "CD=2 1A=0", "value echoed");
  answer(f);
  expect(has("\"outdoor_silent\":true"), "nonzero is on");
  expect(p.applyExtra("outdoor_silent", "off", err), "quiet off");
  f = nextWrite();
  expect(writes(f) == "CD=0 1A=0", "off is 0");
  p.end();
}

static void testFurtherPacking() {
  AcProtocol &p = mideaProtocol();
  String err;
  uint8_t out[MIDEA_FRAME_MAX];
  const MideaProp alone[] = {{MIDEA_PROP_IECO, 13, {0, 1, 1}}, {MIDEA_PROP_BUZZER, 1, {0}}};
  const MideaProp crowded[] = {{MIDEA_PROP_IECO, 13, {0, 1, 1}}, {MIDEA_PROP_JET_COOL, 1, {1}},
                               {MIDEA_PROP_BUZZER, 1, {0}}};
  expect(mideaBuildPropertySet(out, 0, 0, alone, 2) == MIDEA_OFS_DATA + 24 + 1, "iECO and the buzzer: 24 data bytes");
  expect(mideaBuildPropertySet(out, 0, 0, crowded, 3) == 0, "nothing beside them");

  unit = Unit();
  bringUpFurther(3);
  for (const auto &c : {std::make_pair("breeze_away", "off"), std::make_pair("swing_angle_v", "25"),
                        std::make_pair("swing_angle_h", "25"), std::make_pair("fresh_air", "60"),
                        std::make_pair("jet_cool", "on"), std::make_pair("outdoor_silent", "on"),
                        std::make_pair("ieco", "on"), std::make_pair("gear", "50")})
    expect(p.applyExtra(c.first, c.second, err), c.first);
  Bytes f = nextWrite();
  expect(writes(f) == "42=1 9=19 A=19 67=1 1A=0", "what fits, in order");
  expect(p.busy(), "the rest waits");
  answer(f);
  f = nextWrite();
  expect(writes(f) == "4B=1.3C.FF CD=3 48=32 1A=0", "a following frame");
  answer(f);
  f = nextWrite();
  expect(writes(f) == "E3=0.1.1.0.0.0.0.0.0.0.0.0.0 1A=0", "iECO alone");
  answer(f);
  serve(20);
  expect(!p.failedKeys() && !p.busy(), "all taken");

  // The self clean start shares its frame with none of them.
  expect(p.applyExtra("jet_cool", "off", err) && p.startSelfClean(err), "jet cool and a self clean");
  f = nextWrite();
  expect(writes(f) == "67=0 1A=0", "the setting first");
  answer(f);
  f = nextWrite();
  expect(writes(f) == "39=1 1A=0", "the start in a frame of its own");
  p.end();
}

static void testFurtherModes() {
  AcProtocol &p = mideaProtocol();
  String err;
  ClimateCommand heat, off;
  heat.mode = CL_HEAT;
  off.mode = CL_OFF;
  unit = Unit();
  bringUpFurther(1, 1, 1);  // iECO in cool only
  expect(p.applyExtra("ieco", "on", err), "cool: allowed");
  expect(p.apply(heat, err), "then heat");
  Bytes f = next();
  expect(isSet(f), "the set frame goes first");
  answer(f);
  for (int i = 0; i < 6; i++) {
    f = step();
    expect(!isWrite(f), "iECO is not written in heat");
    answer(f);
  }
  expect(has("\"last_error\":\"ieco not sent\"") && (p.failedKeys() & keyBit(AK_IECO)), "dropped and named");
  expect(!p.applyExtra("ieco", "on", err) && !strcmp(err.c_str(), "not allowed in this mode"), "heat is not named by the unit");
  expect(p.applyExtra("ieco", "off", err), "off is taken in any mode");
  expect(p.apply(off, err), "power off");
  expect(p.replacedKeys() & keyBit(AK_IECO), "a waiting write is replaced by mode off");
  serve(6);
  for (const auto &c : {std::make_pair("fresh_air", "40"), std::make_pair("jet_cool", "on"),
                        std::make_pair("outdoor_silent", "on"), std::make_pair("ieco", "off"),
                        std::make_pair("gear", "50")})
    expect(!p.applyExtra(c.first, c.second, err) && !strcmp(err.c_str(), "not allowed while off"), c.first);
  p.end();
}

static void testFurtherRestore() {
  AcProtocol &p = mideaProtocol();
  String err;
  unit = Unit();
  unit.jet = 1;
  unit.ieco = 1;
  unit.gear = 50;
  bringUpFurther(3);
  RestoreSnap snap = {};
  expect(p.restoreSnapshot(snap), "snapshot");
  expect(snap.data[8] == 0 && snap.data[9] == 50 && snap.data[10] == 0x6F, "the further settings, fresh air off");
  unit.freshPower = 1;
  unit.jet = 0;
  unit.ieco = 0;
  unit.gear = 100;
  serve(120);
  expect(p.restoreApply(snap, err), "restore");
  Bytes f = nextWrite();
  expect(writes(f) == "42=1 4B=0.28.FF 67=1 1A=0", "fresh air off is restored");
  answer(f);
  f = nextWrite();
  expect(writes(f) == "CD=0 48=32 1A=0", "quiet off and the gear level");
  answer(f);
  f = nextWrite();
  expect(writes(f) == "E3=0.1.1.0.0.0.0.0.0.0.0.0.0 1A=0", "iECO");
  answer(f);
  // A snapshot taken without them restores none.
  snap.data[8] = snap.data[9] = snap.data[10] = 0;
  serve(20);
  expect(p.restoreApply(snap, err), "older snapshot");
  f = nextWrite();
  expect(writes(f) == "42=1 1A=0", "breeze away only");
  p.end();
}

// The longest documents with every control the module can have.
static void testFurtherDocuments() {
  AcProtocol &p = mideaProtocol();
  String err;
  unit = Unit();
  unit.angleV = unit.angleH = 100;
  unit.freshPower = 1;
  unit.freshSpeed = 100;
  bringUpFurther(3, 3);
  p.applyExtra("swing_angle_v", "100", err);
  nextWrite();
  feedBytes(unitFrame(2, {0xB0, 1, 0x09, 0, 0x11, 0, 0}));
  const std::string x = extras();
  const std::string error = "unit refused swing_angle_v";
  expect(x.find(error) != std::string::npos && x.find("\"gear\":100") != std::string::npos, "every key");
  expect(x.size() - error.size() + (MIDEA_ERROR_MAX - 1) < MIDEA_EXTRAS_MAX - 1, "extras buffer holds the worst case");
  const std::vector<JsonField> fields = apiExtras(x);
  expect(fields.size() == 17, "seventeen extras, a whole document");
  const std::string caps = apiCapabilitiesJson(&p, fields);
  expect(caps.size() < API_CAPABILITIES_RESERVE, "capabilities within the reserve");
  printf("  midea capabilities: %u bytes\n", static_cast<unsigned>(caps.size()));
  for (const char *name : {"Fresh air", "Jet cool", "Quiet outdoor unit", "iECO", "Gear"})
    expect(caps.find(std::string("\"name\":\"") + name + "\"") != std::string::npos, name);
  tplDumpModule(p);

  // Every property that can wait, named at once: whole names within the buffer.
  serve(20);
  for (const auto &c : {std::make_pair("breeze_away", "off"), std::make_pair("swing_angle_v", "25"),
                        std::make_pair("swing_angle_h", "25"), std::make_pair("fresh_air", "60"),
                        std::make_pair("jet_cool", "on"), std::make_pair("outdoor_silent", "on"),
                        std::make_pair("ieco", "on"), std::make_pair("gear", "60")})
    expect(p.applyExtra(c.first, c.second, err), c.first);
  unit.power = false;  // by the unit's remote
  feedBytes(unit.status());
  serve(6);
  expect(has("\"last_error\":\"breeze_away, swing_angle_v, swing_angle_h, fresh_air, jet_cool, outdoor_silent, ieco, "
             "gear not sent\""), "eight names");
  p.end();
}

static void collect(void *ctx, const std::string &topic, const std::string &payload) {
  tplDump(topic, payload);
  static_cast<std::vector<std::pair<std::string, std::string>> *>(ctx)->emplace_back(topic, payload);
}

// The longest documents, and the new keys through the API and discovery.
static void testDocuments() {
  AcProtocol &p = mideaProtocol();
  String err;
  bringUpRead(true);
  unit.angleV = unit.angleH = 100;
  for (int i = 0; i < 4; i++) answer(next());
  p.applyExtra("swing_angle_v", "100", err);
  next();
  feedBytes(unitFrame(2, {0xB0, 1, 0x09, 0, 0x11, 0, 0}));
  const std::string x = extras();
  const std::string error = "unit refused swing_angle_v";
  expect(x.find(error) != std::string::npos && x.find("\"swing_angle_h\":100") != std::string::npos, "all keys");
  // Every switch false, three digit angles and the longest last_error text fit.
  expect(x.size() - error.size() + (MIDEA_ERROR_MAX - 1) < MIDEA_EXTRAS_MAX - 1, "extras buffer holds the worst case");
  const std::vector<JsonField> fields = apiExtras(x);
  expect(fields.size() == 12, "twelve extras, a whole document");

  const std::string caps = apiCapabilitiesJson(&p, fields);
  expect(caps.size() < API_CAPABILITIES_RESERVE, "capabilities within the reserve");
  expect(caps.find("{\"key\":\"self_clean\",\"type\":\"bool\",\"writable\":false,\"name\":\"Self clean running\"}") !=
             std::string::npos, "self clean is not writable");
  for (const char *name : {"Keep air off people", "Ionizer", "Vertical swing angle", "Horizontal swing angle"})
    expect(caps.find(std::string("\"name\":\"") + name + "\"") != std::string::npos, name);
  ApiCommand c;
  std::string why;
  std::vector<JsonField> in;
  auto parse = [&](const char *json) {
    return apiParseObject(json, in, why) && apiParseCommand(in, p, fields, -1, c, why);
  };
  expect(!parse("{\"self_clean\":true}") && why == "read-only key self_clean", "API refuses self_clean");
  expect(parse("{\"swing_angle_v\":25}") && parse("{\"swing_angle_v\":\"25\"}") && parse("{\"ionizer\":true}"),
         "API takes the new keys");
  // 0 as a number or a string reaches the module, which refuses it with its own text.
  for (const char *json : {"{\"swing_angle_v\":0}", "{\"swing_angle_v\":\"0\"}", "{\"swing_angle_h\":\"0\"}"})
    expect(parse(json) && c.extras.size() == 1 && c.extras[0].second == "0", json);
  expect(!parse("{\"swing_angle_v\":\"33\"}") && why == "bad value of swing_angle_v", "unlisted string refused");

  DiscoveryInfo d;
  d.id = "minisplit_1";
  d.name = "minisplit-1";
  d.firmware = "2.0.0";
  d.protocol = p.name();
  d.base = "minisplit/1";
  d.discPrefix = "homeassistant";
  d.caps = p.caps();
  apiTargetSpan(p, d.targetMin, d.targetMax);
  d.extras = fields;
  for (const JsonField &f : fields) {
    if (p.extraReadOnly(f.key.c_str())) d.readOnly.push_back(f.key);
    ExtraInfo info;
    if (p.extraInfo(f.key.c_str(), info)) d.info.emplace_back(f.key, info);
  }
  d.auxSensors = false;
  std::vector<std::pair<std::string, std::string>> out;
  apiDiscovery(d, collect, &out);
  auto payload = [&](const char *topic) {
    for (const auto &m : out)
      if (m.first == topic) return m.second;
    return std::string();
  };
  const std::string select = payload("homeassistant/select/minisplit_1_swing_angle_v/config");
  expect(select.find("\"ops\":[\"1 %\",\"25 %\",\"50 %\",\"75 %\",\"100 %\"]") != std::string::npos, "select");
  expect(select.size() + 80 < 1536, "select payload within the MQTT buffer");
  expect(!payload("homeassistant/binary_sensor/minisplit_1_self_clean/config").empty() &&
             payload("homeassistant/switch/minisplit_1_self_clean/config").empty(), "self clean: binary sensor");
  expect(!payload("homeassistant/switch/minisplit_1_clean_schedule/config").empty(), "weekly self clean switch");
  p.end();
}

// The scheduler and the module together: the night is recorded from what the unit answers.
static void testScheduled() {
  AcProtocol &p = mideaProtocol();
  setenv("TZ", "UTC0", 1);
  tzset();
  const time_t slot = 1798945200;  // Sunday 2027-01-03 03:00 UTC
  for (int refuse = 0; refuse < 2; refuse++) {
    Config c;
    configDefaults(c);
    c.clean_enabled = true;
    CleanScheduler s;
    bringUpRead(false);
    s.tick(c, slot - 1, &p, false);
    s.tick(c, slot, &p, false);
    expect(writes(next()) == "39=1 1A=0", "scheduled start sent");
    s.tick(c, slot + 30, &p, false);
    expect(s.record().result == CLEAN_NONE, "not decided before the reply");
    if (refuse) feedBytes(unitFrame(2, {0xB0, 1, 0x39, 0, 0x11, 1, 0, 0}));
    else {
      feed(CAP_B0_ACK);
      run();
    }
    s.tick(c, slot + 31, &p, false);
    expect(s.record().result == (refuse ? CLEAN_REFUSED : CLEAN_SENT), "night recorded from the reply");
    p.end();
  }
  Config c;
  configDefaults(c);
  c.clean_enabled = true;
  CleanScheduler s;
  bringUpRead(true);
  s.tick(c, slot - 1, &p, false);
  s.tick(c, slot, &p, false);
  expect(s.running() && writes(next()) == "39=1 1A=0", "unit on: started, and to be set back");
  p.end();
}

// A whole night with a running unit: start, clean for 32 minutes, the settings back.
static void testScheduledRestore() {
  AcProtocol &p = mideaProtocol();
  String err;
  setenv("TZ", "UTC0", 1);
  tzset();
  const time_t slot = 1798945200;
  Config c;
  configDefaults(c);
  c.clean_enabled = true;
  c.clean_armed_since = slot - 86400;
  CleanScheduler s;
  bringUpRead(true);
  expect(p.applyExtra("swing_angle_v", "25", err) && p.applyExtra("breeze_away", "on", err), "settings before");
  serve(8);
  RestoreSnap snap = {};
  expect(p.restoreSnapshot(snap) && snap.proto == PROTO_MIDEA && snap.mode == CL_COOL, "snapshot of a running unit");
  time_t t = slot;
  auto second = [&]() {
    const Bytes f = step();
    answer(f);
    s.tick(c, t++, &p, false);
    return f;
  };
  s.tick(c, t++, &p, false);
  for (int i = 0; i < 30; i++) second();
  expect(!unit.power && unit.clean == 1 && s.record().result == CLEAN_SENT && s.record().restore == RESTORE_PENDING,
         "cleaning, unit off");
  expect(p.selfCleanRunning() == 1 && !p.restoreSnapshot(snap), "running; no snapshot of a cleaning unit");
  // The clean loses the angle and breeze away, so that the restore has something to write.
  unit.angleV = 0;
  unit.breeze = 1;
  for (int i = 0; i < 32 * 60; i++) second();
  unit.clean = 0;
  bool set = false, angle = false, zero = false;
  for (int i = 0; i < 90; i++) {
    const Bytes f = second();
    set = set || isSet(f);
    angle = angle || writes(f).find("9=19") != std::string::npos;
    zero = zero || (" " + writes(f)).find(" A=") != std::string::npos;
  }
  expect(set && unit.power && unit.modeByte == 0x48, "set frame: on, cool, 24 C");
  expect(angle && unit.angleV == 25 && unit.breeze == 2, "angle and breeze away written again");
  // The snapshot holds the horizontal angle 0 of a unit with no fixed one: it is not written and nothing is reported.
  expect(!zero && !has("last_error"), "angle 0 not restored");
  expect(s.record().restore == RESTORE_DONE && !s.running(), "restored");
  p.end();
}

// Further cases of the property frames, second set.
static void testRound2Findings() {
  AcProtocol &p = mideaProtocol();
  String err;
  uint32_t minS = 0, maxS = 0;
  p.cleanDuration(minS, maxS);
  expect(minS == 29 * 60 && maxS == 50 * 60, "Midea duration limits");

  // A power off takes the place of a start that has not gone out.
  bringUpRead(true);
  ClimateCommand off;
  off.mode = CL_OFF;
  expect(p.startSelfClean(err) && p.apply(off, err), "start, then off");
  expect(p.selfCleanOutcome() == CSEND_REPLACED, "the start is dropped");
  for (int i = 0; i < 20; i++) {
    const Bytes f = next();
    expect(writes(f).find("39=1") == std::string::npos, "no start after the off");
    answer(f);
  }
  p.end();

  // Property writes of a restore wait while the set reply still shows the unit off.
  for (int comesOn = 0; comesOn < 2; comesOn++) {
    bringUpRead(true);
    expect(p.applyExtra("swing_angle_v", "25", err), "angle");
    serve(8);
    RestoreSnap snap = {};
    expect(p.restoreSnapshot(snap), "snapshot");
    expect(p.apply(off, err), "off");
    serve(8);
    unit.angleV = 0;
    expect(p.restoreApply(snap, err), "restore");
    Bytes f = next();
    for (int i = 0; i < 10 && !isSet(f); i++) {
      answer(f);
      f = next();
    }
    expect(isSet(f) && writes(f).empty(), "the set frame goes first");
    unit.power = false;  // the reply to the set frame: still off
    const Bytes still = unit.status();
    feedBytes(unitFrame(2, Bytes(still.begin() + 10, still.end() - 2)));
    unit.power = comesOn != 0;
    bool angle = false;
    for (int i = 0; i < 20; i++) {
      const Bytes g = next();
      angle = angle || writes(g).find("9=19") != std::string::npos;
      answer(g);
    }
    expect(angle == (comesOn != 0), "angle written once the unit is on, dropped if it stays off");
    p.end();
  }
}

// Further cases of the property frames, first set.
static void testReviewFindings() {
  AcProtocol &p = mideaProtocol();
  String err;
  // Discovery waits for the answer to the last first-round read, not only for its query.
  unit = Unit();
  bringUp();
  for (int i = 0; i < 3; i++) {
    answer(next());
  }
  const Bytes last = next();
  expect(isRead(last, 0x0A) && !p.discoveryReady(), "fourth read sent, not answered: discovery waits");
  answer(last);
  expect(p.discoveryReady(), "answered");
  p.end();
  // A read that is never answered ends the wait with its timeout.
  unit = Unit();
  bringUp();
  for (int i = 0; i < 3; i++) answer(next());
  next();
  serve(3);
  expect(p.discoveryReady(), "timed out: discovery goes");
  p.end();

  // 0x0039 unanswered three times in a row: not known any more, and commands are taken again.
  bringUpRead(false);
  unit.clean = 1;
  for (int i = 0; i < 4; i++) answer(next());
  expect(p.selfCleanRunning() == 1, "cleaning");
  for (int i = 0; i < 3; i++) {
    expect(isRead(next(), 0x39), "asked");
    serve(3);
  }
  ClimateCommand off;
  off.mode = CL_OFF;
  expect(p.selfCleanRunning() == -1 && p.apply(off, err), "unanswered: not stuck");
  p.end();

  // A late reply to an earlier write does not end a clean start.
  bringUpRead(false);
  expect(p.startSelfClean(err), "queued");
  expect(isWrite(next()), "on the wire");
  feedBytes(unitFrame(2, {0xB0, 1, 0x42, 0, 0, 1, 2, 0}));
  expect(p.selfCleanOutcome() == CSEND_PENDING, "another write's reply is not ours");
  feedBytes(unitFrame(2, {0xB0, 1, 0x39, 0, 0x11, 1, 0, 0}));
  expect(p.selfCleanOutcome() == CSEND_REFUSED, "the refusal still arrives");
  p.end();

  // While the start is on the wire only a switch on is taken.
  bringUpRead(true);
  expect(p.startSelfClean(err), "queued");
  expect(isWrite(next()), "on the wire");
  ClimateCommand warm, cool;
  warm.target = 22.0f;
  cool.mode = CL_COOL;
  expect(!p.apply(warm, err) && !p.apply(off, err) && !p.applyExtra("fahrenheit", "on", err), "refused on the wire");
  // Mode and preset in one command.
  expect(p.apply(cool, err), "switch on accepted");
  p.end();
  bringUpRead(false);
  unit.clean = 1;
  for (int i = 0; i < 4; i++) answer(next());
  expect(!p.applyExtra("turbo", "on", err), "preset alone refused while cleaning");
  expect(p.apply(cool, err) && p.applyExtra("turbo", "on", err), "preset with the switch on taken");
  p.end();

  // A system set to Fahrenheit: 72 F and 74 F.
  bringUpRead(true);
  warm.target = 22.2222f;
  expect(p.apply(warm, err), "72 F taken");
  answer(next());
  expect(p.state().target == 22.0f, "as 22.0");
  warm.target = 23.3333f;
  expect(p.apply(warm, err), "74 F taken");
  answer(next());
  expect(p.state().target == 23.5f, "as 23.5");
  ExtraInfo info;
  expect(p.extraInfo("breeze_away", info) && info.help &&
             !strcmp(info.help, "Aims the louvers so the air does not blow straight at people. Cool, dry and fan only."),
         "help text");
  p.end();
}

// The state document as apiv1.cpp builds it for this module.
static std::string stateDoc(const CommandSeq &q) {
  AcProtocol &p = mideaProtocol();
  String x;
  p.extrasJson(x);
  return apiClimateJson(p.name(), p.linkUp(), &p.state(), x.c_str(), q.done, p.failedKeys());
}
static bool stateHas(const CommandSeq &q, const std::string &part) { return stateDoc(q).find(part) != std::string::npos; }

// "cmd_seq" follows the last number only while the
// module has nothing outstanding, and "error_keys" names every setting that was taken and then not sent or refused.
static void testCommandIdentity() {
  AcProtocol &p = mideaProtocol();
  String err;
  CommandSeq q;
  q.start(100);
  // A POST as apiv1.cpp takes it: queued, numbered, and apiLoop() looks at the module.
  auto post = [&]() {
    const uint16_t n = q.take();
    p.numbered(n);
    q.poll(&p);
    return n;
  };
  auto pass = [&](const Bytes &f) {
    answer(f);
    q.poll(&p);
  };
  auto nextWrite = [&]() {
    Bytes f = next();
    for (int i = 0; i < 8 && !isWrite(f); i++) {
      pass(f);
      f = next();
    }
    return f;
  };
  auto drain = [&](int n) {
    for (int i = 0; i < n; i++) pass(step());
  };
  ClimateCommand cool, heat, warm, off, low;
  cool.mode = CL_COOL;
  heat.mode = CL_HEAT;
  warm.target = 22.0f;
  off.mode = CL_OFF;
  low.fan = CF_LOW;

  // Two commands merged into one frame finish together.
  bringUpRead(true);
  expect(!p.busy() && p.failedKeys() == 0, "seq: nothing outstanding after the start");
  q.poll(&p);
  expect(p.apply(heat, err), "seq: heat");
  const uint16_t first = post();
  expect(p.apply(warm, err), "seq: set point");
  const uint16_t second = post();
  expect(first == 101 && second == 102 && q.done == 100 && p.busy(), "seq: numbered, not finished while queued");
  Bytes f = next();
  expect(isSet(f) && q.done == 100 && p.busy(), "seq: one frame, on the wire, not finished");
  pass(f);
  expect(!p.busy() && q.done == 102 && stateHas(q, "\"cmd_seq\":102,\"extras\":"), "seq: both finished by the answer");

  // One command split into two frames is finished by the second answer (a preset kept over a mode change).
  bringUpRead(true);
  q.poll(&p);
  expect(p.applyExtra("turbo", "on", err) && p.apply(heat, err), "seq: heat with turbo");
  const uint16_t split = post();
  f = next();
  expect(isSet(f), "seq: first frame");
  pass(f);
  expect(p.busy() && q.done != split, "seq: not finished between the frames");
  f = next();
  expect(isSet(f), "seq: second frame");
  pass(f);
  expect(!p.busy() && q.done == split, "seq: finished");

  // A property write that is held back keeps the number back while a later set frame completes.
  bringUpRead(false);
  q.poll(&p);
  expect(p.apply(cool, err) && p.applyExtra("swing_angle_v", "25", err), "held: switch on with an angle");
  const uint16_t held = post();
  f = next();
  expect(isSet(f), "held: the set frame goes first");
  answer(f);
  q.poll(&p);
  expect(p.busy() && q.done != held, "held: the write still waits");
  f = next();
  expect(isWrite(f), "held: then the write");
  expect(p.busy() && q.done != held, "held: on the wire");
  pass(f);
  expect(!p.busy() && q.done == held && p.failedKeys() == 0, "held: finished by the write's reply");

  // Round 17 review W4: a numbered write that is skipped leaves its number behind for no later one.
  bringUpRead(true);
  q.poll(&p);
  expect(p.applyExtra("swing_angle_v", "25", err), "skipped: angle");
  post();
  expect(p.apply(off, err), "skipped: off before the write goes");
  post();
  drain(4);
  expect(!p.busy() && (p.failedKeys() & keyBit(AK_SWING_ANGLE_V)), "skipped: not sent");
  expect(p.apply(cool, err) && p.applyExtra("swing_angle_v", "25", err), "skipped: a write without a number waits");
  p.numbered(0);
  expect(p.apply(warm, err), "skipped: a set point behind it");
  const uint16_t after = post();
  f = next();
  expect(isSet(f), "skipped: the set frame");
  pass(f);
  expect(p.busy() && q.done == after, "skipped: the set point is finished while the write waits");
  drain(4);

  // A command that writes no property is not held back by a write that waits.
  bringUpRead(false);
  q.poll(&p);
  expect(p.apply(cool, err) && p.applyExtra("swing_angle_v", "25", err), "borrowed: an MQTT write waits");
  p.numbered(0);
  expect(p.apply(warm, err), "borrowed: a POSTed set point");
  const uint16_t plain = post();
  f = next();
  expect(isSet(f), "borrowed: the set frame");
  pass(f);
  expect(p.busy() && q.done == plain, "borrowed: finished while the write waits");
  drain(4);
  // One that asks for the waiting write again waits for it.
  bringUpRead(false);
  q.poll(&p);
  expect(p.apply(cool, err) && p.applyExtra("swing_angle_v", "25", err), "asked: a write waits");
  p.numbered(0);
  expect(p.applyExtra("swing_angle_v", "25", err), "asked: POSTed again");
  const uint16_t asked = post();
  f = next();
  expect(isSet(f), "asked: the set frame");
  pass(f);
  expect(p.busy() && q.done != asked, "asked: held by the write");
  drain(4);
  expect(!p.busy() && q.done == asked, "asked: finished by it");

  // Refused by the unit: the key is named until a newer command for it is taken; others stay.
  expect(p.applyExtra("swing_angle_v", "50", err), "refused: angle");
  post();
  f = nextWrite();
  feedBytes(unitFrame(2, {0xB0, 1, 0x09, 0, 0x11, 1, 0, 0}));
  q.poll(&p);
  expect(isWrite(f) && !p.busy() && p.failedKeys() == keyBit(AK_SWING_ANGLE_V) &&
             stateHas(q, "\"error_keys\":[\"swing_angle_v\"],\"extras\":"), "refused: named");
  drain(3);
  expect(p.apply(warm, err) && p.failedKeys() == keyBit(AK_SWING_ANGLE_V), "refused: another command keeps it");
  post();
  drain(3);
  expect(p.applyExtra("swing_angle_v", "75", err) && p.failedKeys() == 0, "refused: a newer one for the key clears it");
  post();
  drain(4);
  expect(!stateHas(q, "error_keys"), "refused: left out when nothing failed");

  // Unanswered write: named, unless a newer value for the key waits.
  expect(p.applyExtra("swing_angle_h", "25", err), "unanswered: angle");
  f = nextWrite();
  expect(isWrite(f) && p.applyExtra("swing_angle_h", "50", err), "unanswered: a newer one while on the wire");
  for (int i = 0; i < 2; i++) { fake_ms += 2000; run(); }
  fake_ms += 2000;
  sent.clear();
  mideaProtocol().loop();
  expect(p.failedKeys() == 0, "unanswered: the newer value is not failed");
  drain(6);
  expect(p.failedKeys() == 0 && !p.busy(), "unanswered: newer value written");
  expect(p.applyExtra("swing_angle_h", "25", err), "unanswered: again");
  f = nextWrite();
  for (int i = 0; i < 3; i++) { fake_ms += 2000; run(); }
  sent.clear();
  expect(p.failedKeys() == keyBit(AK_SWING_ANGLE_H) && !p.busy(), "unanswered: named");

  // Left out of the set frame: every one of them, not only the one "last_error" names.
  bringUpRead(true);
  expect(p.apply(low, err) && p.apply(off, err), "dropped: fan, then off");
  drain(2);
  expect(p.failedKeys() == keyBit(AK_FAN), "dropped: fan");
  ClimateCommand both;
  both.fan = CF_LOW;
  both.swing = CS_BOTH;
  bringUpRead(true);
  expect(p.apply(both, err) && p.apply(off, err), "dropped: fan and swing, then off");
  drain(2);
  expect(p.failedKeys() == (keyBit(AK_FAN) | keyBit(AK_SWING)) &&
             stateHas(q, "\"error_keys\":[\"fan\",\"swing\"]"), "dropped: both named");
  // A preset replaced by another one.
  bringUpRead(true);
  expect(p.applyExtra("eco", "on", err) && p.applyExtra("turbo", "on", err) && p.failedKeys() == keyBit(AK_ECO),
         "dropped: replaced preset");

  // Link lost with a set frame on the wire and another command queued.
  bringUpRead(true);
  q.poll(&p);
  expect(p.apply(heat, err), "link: heat");
  post();
  f = next();
  expect(isSet(f) && p.apply(warm, err), "link: set point queued behind it");
  const uint16_t lost = post();
  fake_ms += 10000;
  run();
  q.poll(&p);
  expect(p.failedKeys() == (keyBit(AK_MODE) | keyBit(AK_TARGET)) && !p.busy() && q.done == lost, "link: both named");

  // The TCP bridge pauses the module: what waited is dropped and finished.
  bringUpRead(true);
  expect(p.failedKeys() == 0, "pause: begin() clears the keys");
  expect(p.apply(heat, err) && p.applyExtra("swing_angle_v", "25", err), "pause: queued");
  const uint16_t paused = post();
  expect(q.done != paused, "pause: waiting");
  p.setPaused(true);
  q.poll(&p);
  expect(!p.busy() && q.done == paused && p.failedKeys() == (keyBit(AK_MODE) | keyBit(AK_SWING_ANGLE_V)),
         "pause: finished and named");
  expect(stateHas(q, "\"error_keys\":[\"mode\",\"swing_angle_v\"]"), "pause: in the state");
  p.setPaused(false);

  // An unbroken stream: each frame's commands finish with its answer while newer ones wait (round 16 review V8).
  bringUpRead(true);
  q.poll(&p);
  expect(p.apply(heat, err), "stream: heat");
  uint16_t before = post();
  f = next();
  for (int i = 0; i < 4; i++) {
    expect(isSet(f) && p.apply(i % 2 ? heat : cool, err), "stream: the next one while a frame is out");
    const uint16_t after = post();
    expect(q.done != before && p.busy(), "stream: not finished before its answer");
    pass(f);
    expect(p.busy() && q.done == before, "stream: finished while the next is queued");
    before = after;
    f = next();
  }
  pass(f);
  expect(!p.busy() && q.done == before, "stream: the last");

  // Off for a preset that is not selected queues nothing and so can fail nothing (round 16 review V3).
  bringUpRead(true);
  expect(p.applyExtra("turbo", "off", err) && !p.busy(), "unselected preset: nothing queued");
  p.setPaused(true);
  expect(p.failedKeys() == 0, "unselected preset: nothing fails at the pause");
  p.setPaused(false);
  bringUpRead(true);
  expect(p.applyExtra("eco", "on", err) && p.applyExtra("turbo", "off", err), "unselected preset: beside a queued one");
  p.setPaused(true);
  expect(p.failedKeys() == keyBit(AK_ECO), "unselected preset: only the queued one fails");
  p.setPaused(false);

  // MQTT, /api/cmd and the self clean take no number: they only keep the module busy.
  bringUpRead(true);
  q.poll(&p);
  const uint16_t done = q.done;
  expect(p.apply(heat, err), "no number: queued");
  q.poll(&p);
  expect(p.busy() && q.done == done && q.last == done, "no number: busy, the count unchanged");
  drain(3);
  expect(!p.busy() && q.done == done, "no number: done");

  // The restore of the self clean drops what a user still had queued.
  bringUpRead(true);
  RestoreSnap snap = {};
  expect(p.restoreSnapshot(snap), "restore: snapshot");
  expect(p.applyExtra("fahrenheit", "on", err) && p.applyExtra("swing_angle_v", "25", err), "restore: user settings");
  expect(p.restoreApply(snap, err), "restore: applied");
  expect((p.failedKeys() & keyBit(AK_FAHRENHEIT)) && !(p.failedKeys() & keyBit(AK_MODE)), "restore: user key named");
  p.end();
}

// The presets, fan and swing one setting turns off (M1..M8,
// C4, C9, Q5). The set frame has to be that of the settings that stand, and the others are named.
struct Cmd {
  const char *key, *value;
};
static bool give(const Cmd &c) {
  AcProtocol &p = mideaProtocol();
  String err;
  ClimateCommand n;
  const std::string k = c.key, v = c.value;
  if (k == "mode") n.mode = v == "off" ? CL_OFF : v == "heat" ? CL_HEAT : v == "auto" ? CL_AUTO : CL_COOL;
  else if (k == "fan") n.fan = CF_LOW;
  else if (k == "swing") n.swing = CS_BOTH;
  else return p.applyExtra(c.key, c.value, err);
  return p.apply(n, err);
}
// The set frame the module sends for cmds from a unit that is on and cooling.
static Bytes setFor(const std::vector<Cmd> &cmds, const char *what) {
  mideaProtocol().end();
  bringUpRead(true);
  for (const Cmd &c : cmds) expect(give(c), what);
  return next();
}
static void testExclusions() {
  AcProtocol &p = mideaProtocol();
  String err;
  const uint32_t turbo = keyBit(AK_TURBO), eco = keyBit(AK_ECO), fan = keyBit(AK_FAN), swing = keyBit(AK_SWING);
  struct Case {
    const char *what;
    std::vector<Cmd> cmds, stand;
    uint32_t gone;
  };
  const std::vector<Case> cases = {
      {"M1 turbo, eco", {{"turbo", "on"}, {"eco", "on"}}, {{"eco", "on"}}, turbo},
      {"M2 eco, turbo off", {{"eco", "on"}, {"turbo", "off"}}, {{"eco", "on"}}, 0},
      {"M3 eco, heat", {{"eco", "on"}, {"mode", "heat"}}, {{"mode", "heat"}}, eco},
      {"M4 fan, eco", {{"fan", "low"}, {"eco", "on"}}, {{"eco", "on"}}, fan},
      {"M4 fan, auto mode", {{"fan", "low"}, {"mode", "auto"}}, {{"mode", "auto"}}, fan},
      {"M5 fan, off", {{"fan", "low"}, {"mode", "off"}}, {{"mode", "off"}}, fan},
      {"M5 swing, off", {{"swing", "both"}, {"mode", "off"}}, {{"mode", "off"}}, swing},
      {"Q5 turbo, eco on and off, turbo", {{"turbo", "on"}, {"eco", "on"}, {"eco", "off"}, {"turbo", "on"}},
       {{"turbo", "on"}}, 0},
      {"Q5 turbo, eco, turbo", {{"turbo", "on"}, {"eco", "on"}, {"turbo", "on"}}, {{"turbo", "on"}}, eco},
  };
  for (const Case &c : cases) {
    const Bytes want = setFor(c.stand, c.what);
    const Bytes got = setFor(c.cmds, c.what);
    if (got != want || p.failedKeys() != c.gone || p.replacedKeys() != c.gone)
      printf("%s: failed %X replaced %X\n", c.what, unsigned(p.failedKeys()), unsigned(p.replacedKeys()));
    expect(isSet(got) && got == want, c.what);
    expect(p.failedKeys() == c.gone && p.replacedKeys() == c.gone && !has("last_error"), c.what);
  }
  expect(give({"eco", "on"}) && p.replacedKeys() == 0, "a newer command clears it");

  // C4: the unit cools with sleep; eco is queued, heat drops it, and sleep off still reaches the unit.
  const auto sleeping = [&](const std::vector<Cmd> &cmds) {
    p.end();
    bringUpRead(true);
    Bytes st = unit.status();
    st = Bytes(st.begin() + 10, st.end() - 2);
    st[10] |= 0x01;  // midea_frame.cpp: byte 10, sleep
    feedBytes(unitFrame(3, st));
    run();
    for (const Cmd &c : cmds) expect(give(c), "C4");
    return next();
  };
  const Bytes want = sleeping({{"mode", "heat"}, {"sleep", "off"}});
  const Bytes got = sleeping({{"eco", "on"}, {"mode", "heat"}, {"sleep", "off"}});
  expect(isSet(got) && got == want && !(got[MIDEA_OFS_DATA + 10] & 0x01), "C4: sleep off is sent");
  expect(p.replacedKeys() == eco && p.failedKeys() == eco, "C4: eco named");

  // M8: a command that takes a waiting self clean's place is told by its outcome, not by a key.
  p.end();
  bringUpRead(true);
  expect(p.startSelfClean(err) && give({"mode", "heat"}), "M8: clean, then heat");
  expect(p.selfCleanOutcome() == CSEND_REPLACED && p.failedKeys() == 0 && p.replacedKeys() == 0, "M8: not a key");

  // C9: a restore takes the place of what a user still has queued.
  p.end();
  bringUpRead(true);
  RestoreSnap snap;
  expect(p.restoreSnapshot(snap) && give({"eco", "on"}) && p.restoreApply(snap, err), "C9: eco, then a restore");
  expect(p.replacedKeys() == eco && p.failedKeys() == eco, "C9: eco named");
  p.end();
}

// ---- The command sequence test (pairs.h).
// The unit: the status bytes C0, power, mode and set point, fan, ..., and the values of the properties.
struct PairUnit {
  Bytes st;
  uint8_t clean, breeze, angleV, angleH;
};
static void pairAnswer(PairUnit &u, const Bytes &f) {
  const uint8_t *d = f.data() + MIDEA_OFS_DATA;
  if (isStatus(f)) feedBytes(unitFrame(3, u.st));
  else if (isSet(f)) {
    // StatusData.h:69-136: the bytes of a set frame where the status has them; eco is asked with 0x80 and reported
    // with 0x10.
    u.st[1] = d[1] & 0x01;
    for (int i : {2, 3, 7, 8, 10, 21}) u.st[i] = d[i];
    u.st[9] = static_cast<uint8_t>((d[9] & 0x20) | ((d[9] & 0x80) ? 0x10 : 0));
    feedBytes(unitFrame(2, u.st));
  } else if (f.size() > 14 && d[0] == 0xB1) {
    const uint16_t id = static_cast<uint16_t>(f[12] | (f[13] << 8));
    const uint8_t v = id == 0x39 ? u.clean : id == 0x42 ? u.breeze : id == 0x09 ? u.angleV : u.angleH;
    feedBytes(unitFrame(3, {0xB1, 1, f[12], f[13], 0, 1, v, 0}));
  } else if (isWrite(f)) {
    Bytes r = {0xB0, f[11]};
    for (size_t i = 0, at = 12; i < f[11]; i++, at += 4) {
      const uint16_t id = static_cast<uint16_t>(f[at] | (f[at + 1] << 8));
      if (id == 0x42) u.breeze = f[at + 3];
      if (id == 0x09) u.angleV = f[at + 3];
      if (id == 0x0A) u.angleH = f[at + 3];
      r.insert(r.end(), {f[at], f[at + 1], 0, 1, f[at + 3]});
    }
    r.push_back(0);
    feedBytes(unitFrame(2, r));
  }
}
static RestoreSnap pairSnap;  // the settings of the unit before the sequence
static bool giveItem(const PairItem &c) {
  AcProtocol &p = mideaProtocol();
  String err;
  ClimateCommand n;
  const std::string &k = c.key, &v = c.value;
  if (k == "selfclean") return p.startSelfClean(err);
  if (k == "restore") return p.restoreApply(pairSnap, err);
  if (k == "report") {
    feed(CAPS_REPLY);
    run();
    return true;
  }
  if (k == "mode")
    n.mode = v == "off" ? CL_OFF : v == "auto" ? CL_AUTO : v == "cool" ? CL_COOL : v == "dry" ? CL_DRY
             : v == "heat" ? CL_HEAT : CL_FAN;
  else if (k == "fan")
    n.fan = v == "auto" ? CF_AUTO : v == "low" ? CF_LOW : v == "medium" ? CF_MEDIUM : v == "high" ? CF_HIGH
            : v == "turbo" ? CF_TURBO : CF_QUIET;
  else if (k == "swing") n.swing = v == "off" ? CS_OFF : v == "vertical" ? CS_VERTICAL : v == "horizontal" ? CS_HORIZONTAL : CS_BOTH;
  else if (k == "target") n.target = static_cast<float>(atof(v.c_str()));
  else return p.applyExtra(c.key.c_str(), c.value.c_str(), err);
  return p.apply(n, err);
}
// Whether the unit's status and property values hold the value of c.
static bool holds(const PairUnit &u, const PairItem &c) {
  MideaStatus s;
  const Bytes frame = unitFrame(3, u.st);
  mideaParseStatus(frame.data(), frame.size(), s);
  const std::string &k = c.key, &v = c.value;
  if (k == "mode") {
    if (v == "off") return !s.power;
    const int m = v == "auto" ? MM_AUTO : v == "cool" ? MM_COOL : v == "dry" ? MM_DRY : v == "heat" ? MM_HEAT : MM_FAN_ONLY;
    return s.power && s.mode == m;
  }
  if ((k == "fan" || k == "swing") && !s.power) return false;  // an off unit keeps what it had
  if (k == "fan")
    return s.fan == (v == "auto" ? MIDEA_FAN_AUTO : v == "low" ? MIDEA_FAN_LOW : v == "medium" ? MIDEA_FAN_MEDIUM
                     : v == "high" ? MIDEA_FAN_HIGH : v == "turbo" ? MIDEA_FAN_TURBO : MIDEA_FAN_SILENT);
  if (k == "swing")
    return s.swing == (v == "off" ? MIDEA_SWING_OFF : v == "vertical" ? MIDEA_SWING_VERTICAL
                       : v == "horizontal" ? MIDEA_SWING_HORIZONTAL : MIDEA_SWING_BOTH);
  if (k == "target") return s.target == static_cast<float>(atof(v.c_str()));
  if (k == "swing_angle_v") return u.angleV == atoi(v.c_str());
  if (k == "swing_angle_h") return u.angleH == atoi(v.c_str());
  if (k == "breeze_away") return (u.breeze == 2) == (v == "on");
  if (k == "beeper") return true;  // no status carries it
  bool on = false;
  if (k == "eco") on = s.preset == MP_ECO;
  else if (k == "turbo") on = s.preset == MP_TURBO;
  else if (k == "sleep") on = s.preset == MP_SLEEP;
  else if (k == "freeze_protection") on = s.preset == MP_FREEZE_PROTECTION;
  else if (k == "fahrenheit") on = u.st[10] & MIDEA_RAW_FAHRENHEIT_BIT;
  else if (k == "ionizer") on = u.st[9] & MIDEA_RAW_ANION_BIT;
  return on == (v == "on");
}
static void testPairs() {
  enum { COOL, FAN, HEAT, OFF };
  static const PairCase CASES[] = {
      // M1: a preset on drops a waiting other preset.
      {COOL, "eco=on turbo=on", "eco", "eco"},
      {COOL, "turbo=on eco=on", "turbo", "turbo"},
      {HEAT, "sleep=on turbo=on", "sleep", "sleep"},
      {HEAT, "turbo=on freeze_protection=on", "turbo", "turbo"},
      // M2: a preset off leaves a waiting other preset queued.
      {COOL, "eco=on turbo=off", "", ""},
      {COOL, "turbo=off eco=on", "", ""},
      {COOL, "eco=on eco=off", "", ""},
      // M3: a mode without the preset drops it.
      {COOL, "turbo=on mode=dry", "turbo", "turbo"},
      {COOL, "mode=dry turbo=on", nullptr, nullptr},
      {COOL, "eco=on mode=heat", "eco", "eco"},
      {COOL, "mode=heat eco=on", nullptr, nullptr},
      {HEAT, "freeze_protection=on mode=cool", "freeze_protection", "freeze_protection"},
      {HEAT, "mode=cool eco=on", "", ""},
      // M4: a preset or the auto mode keeps the fan at auto.
      {COOL, "fan=low eco=on", "fan", "fan"},
      {COOL, "eco=on fan=low", nullptr, nullptr},
      {COOL, "fan=low mode=auto", "fan", "fan"},
      {COOL, "mode=auto fan=low", nullptr, nullptr},
      {COOL, "fan=turbo sleep=on", "fan", "fan"},
      // M5: mode off has no fan and no swing.
      {COOL, "fan=low mode=off", "fan", "fan"},
      {COOL, "mode=off fan=low", nullptr, nullptr},
      {COOL, "swing=vertical mode=off", "swing", "swing"},
      {COOL, "mode=off swing=both", nullptr, nullptr},
      {COOL, "swing=off mode=off", "swing", "swing"},
      // M6: a set point outside the range of its mode. "report=caps" is the unit reporting narrower ranges (cool 17..30,
      // heat 16..31): a command that no longer fits is refused after it, and one taken before it is not sent.
      {HEAT, "report=caps target=16 mode=cool", nullptr, nullptr},
      {HEAT, "report=caps mode=cool target=16", nullptr, nullptr},
      {COOL, "report=caps target=16", nullptr, nullptr},
      {COOL, "target=16 report=caps", "target", ""},
      // M7: no breeze away or swing angle for a unit off, no breeze away for a mode without it.
      {COOL, "swing_angle_v=25 mode=off", "swing_angle_v", "swing_angle_v"},
      {COOL, "mode=off swing_angle_v=25", nullptr, nullptr},
      {COOL, "breeze_away=on mode=heat", "breeze_away", "breeze_away"},
      {COOL, "mode=heat breeze_away=on", nullptr, nullptr},
      {COOL, "breeze_away=off mode=off", "breeze_away", "breeze_away"},
      {COOL, "selfclean=now swing_angle_h=50", "", ""},
      // M8: a mode command takes the place of a waiting self clean; told by the outcome, not by a key.
      {COOL, "selfclean=now mode=heat", "", ""},
      {COOL, "mode=heat selfclean=now", "", ""},
      // C9: a restore takes the place of what a user still has queued.
      {COOL, "eco=on restore=now", "eco", "eco"},
      {COOL, "restore=now eco=on", "", ""},
      {COOL, "swing_angle_v=25 restore=now", "", ""},
      // Three commands and fan first.
      {COOL, "fan=low eco=on eco=off", "fan", "fan"},
      {COOL, "fan=turbo mode=off mode=cool", "fan", "fan"},
      {COOL, "eco=on turbo=on eco=on", "turbo", "turbo"},
      {COOL, "turbo=on mode=dry mode=cool", "turbo", "turbo"},
  };
  // Unit::status() with another mode byte (mode << 5 | set point 24) and no swing.
  const struct { const char *name; uint8_t mode; bool power; } STATES[] = {
      {"midea cool", MM_COOL, true}, {"midea fan", MM_FAN_ONLY, true}, {"midea heat", MM_HEAT, true},
      {"midea off", MM_COOL, false}};
  int runs = 0, broken = 0;
  for (const PairCase &pc : CASES) {
    const auto &st = STATES[pc.state];
    runs++;
    broken += pairCheck(st.name, pc, false, [&](const PairSeq &s) {
      AcProtocol &p = mideaProtocol();
      PairOutcome o;
      p.end();
      unit = Unit();
      unit.power = st.power;
      unit.modeByte = static_cast<uint8_t>(st.mode << 5 | 8);
      // Breeze away starts as the opposite of what is asked, so that the unit's value shows whether it was written.
      for (const PairItem &c : s)
        if (c.key == "breeze_away" && c.value == "off") unit.breeze = 2;
      String err;
      bringUp();
      serve(9);
      const Bytes base = unit.status();
      PairUnit u{Bytes(base.begin() + MIDEA_OFS_DATA, base.end() - 2), 0, unit.breeze, 0, 0};
      u.st[7] = 0x30;
      feedBytes(unitFrame(3, u.st));
      p.applyExtra("beeper", "off", err);
      expect(p.restoreSnapshot(pairSnap) == st.power, "pairs: snapshot");
      sent.clear();
      pairGive(o, s, giveItem);
      if (!o.accepted) return o;
      for (int i = 0; i < 16; i++) pairAnswer(u, step());
      for (const PairItem &c : s) o.carried.push_back(c.bit && holds(u, c));
      // M8: the clean that a mode command took the place of is told so; one queued after it is not.
      if (s[0].key == "selfclean" && s.back().key == "mode" && p.selfCleanOutcome() != CSEND_REPLACED) o.accepted = false;
      if (s.back().key == "selfclean" && p.selfCleanOutcome() == CSEND_REPLACED) o.accepted = false;
      o.failed = p.failedKeys();
      o.replaced = p.replacedKeys();
      return o;
    });
  }
  printf("midea sequences: %d run, %d rules broken\n", runs, broken);
  expect(broken == 0 && runs <= 60, "sequences: every loss is named, within the test budget");
  mideaProtocol().end();
}

// ---- Group queries.

// The frames the MRCOOL answered (captured on an MRCOOL unit, 2026-12-28): message id and group.
static const struct { uint8_t group, msgId; const char *tx; } GROUP_TX[] = {
    {1, 0x20, "AA 20 AC 8C 00 00 00 00 00 03 41 21 01 41 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 20 B8 29"},
    {2, 0x21, "AA 20 AC 8C 00 00 00 00 00 03 41 21 01 42 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 21 40 9F"},
    {5, 0x23, "AA 20 AC 8C 00 00 00 00 00 03 41 21 01 45 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 23 CB 0F"},
    {7, 0x24, "AA 20 AC 8C 00 00 00 00 00 03 41 21 01 47 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 24 8C 4B"},
};

static bool parseGroup(const Bytes &f, uint8_t g, MideaGroupData &d) { return mideaParseGroupReply(f.data(), f.size(), g, d); }

// A reply frame with the given data bytes, the last of them the check byte as it is.
static Bytes rawFrame(uint8_t type, const Bytes &data) {
  Bytes f(MIDEA_FRAME_MAX);
  f.resize(mideaBuildFrame(f.data(), type, 2, data.data(), data.size()));
  return f;
}

static void testGroupFrames() {
  uint8_t f[MIDEA_FRAME_MAX];
  for (const auto &t : GROUP_TX) {
    const size_t n = mideaBuildGroupQuery(f, t.msgId, 0, t.group);
    expect(bytesAre(f, n, t.tx), "group query: the frame the MRCOOL answered");
  }
  for (uint8_t g : {0, 3, 4, 6, 8, 0x11})
    expect(!mideaBuildGroupQuery(f, 1, 0, g), "no frame for a group that is not served");

  MideaGroupData d = {};
  expect(parseGroup(hx(G1_RX), 1, d), "group 1 reply");
  expect(d.compressorHz == 0 && d.compressorTargetHz == 0 && d.compressorAmps == 1 && d.supplyVolts == 247,
         "group 1: frequency, target, current, voltage");
  expect(near(d.coilIndoor, 28.0f) && near(d.coilOutdoor, 21.5f) && near(d.discharge, 37.0f), "group 1: temperatures");
  expect(parseGroup(hx(G2_RX), 2, d) && d.indoorFanTargetRpm == 840 && d.indoorFanRpm == 840 && d.supplyVolts == 247,
         "group 2: indoor fan 0x69 -> 840 rpm, target and actual");
  d.outdoorFanRpm = 1;
  d.humidity = 9;
  d.defrost = true;
  expect(parseGroup(hx(G5_RX), 5, d) && d.outdoorFanRpm == 0 && d.humidity == 0 && !d.defrost && d.supplyVolts == 247 &&
             d.indoorFanRpm == 840,
         "group 5: no humidity sensor, no defrost, its fields only");
  expect(parseGroup(unitFrame(3, {0xC1, 0x21, 1, 0x45, 47, 0, 0, 0, 0, 0, 1, 0x5A}), 5, d) && d.humidity == 47 && d.defrost,
         "group 5: humidity and defrost");
  expect(parseGroup(hx(G7_RX), 7, d) && d.outdoorPowerW == 5, "group 7: outdoor unit power");

  // The values of the heating sample 19:56:11 of the inverter watch, in the captured layout.
  expect(parseGroup(unitFrame(3, {0xC1, 0x21, 1, 0x41, 56, 23, 0, 7, 251, 3, 84, 106, 40, 60, 39, 0}), 1, d) &&
             d.compressorHz == 56 && d.compressorTargetHz == 23 && d.compressorAmps == 7 && d.supplyVolts == 251 &&
             near(d.coilIndoor, 38.0f) && near(d.coilOutdoor, -5.0f) && near(d.discharge, 39.0f),
         "group 1 while heating");
  expect(parseGroup(unitFrame(3, {0xC1, 0x21, 1, 0x45, 0, 0, 0, 0, 103, 0, 0, 0x5A}), 5, d) && d.outdoorFanRpm == 824,
         "group 5 while heating");
  expect(parseGroup(unitFrame(3, {0xC1, 0x21, 1, 0x47, 0, 0, 0, 0, 0, 0, 0xFC, 0x06, 0x5A}), 7, d) && d.outdoorPowerW == 1788,
         "group 7 while heating");
  expect(parseGroup(unitFrame(3, {0xC1, 0x21, 1, 0x41, 0, 0, 0, 1, 247, 3, 84, 0xFF, 0xFF, 80, 0xFF, 0x5A}), 1, d) &&
             std::isnan(d.coilIndoor) && std::isnan(d.coilOutdoor) && std::isnan(d.discharge),
         "0xFF is no temperature");

  // Check byte: CRC-8 (above), 2's-complement sum, neither.
  Bytes data = {0xC1, 0x21, 1, 0x45, 0, 0, 0, 0, 100, 0, 0, 0x5A};
  uint8_t sum = 0;
  for (uint8_t b : data) sum += b;
  Bytes good = data;
  good.push_back(static_cast<uint8_t>(~sum + 1));
  expect(parseGroup(rawFrame(3, good), 5, d) && d.outdoorFanRpm == 800, "2's-complement check byte");
  Bytes bad = data;
  uint8_t wrong = 0;
  while (wrong == static_cast<uint8_t>(~sum + 1) || wrong == mideaCrc8(data.data(), data.size())) wrong++;
  bad.push_back(wrong);
  d.outdoorFanRpm = 7;
  expect(!parseGroup(rawFrame(3, bad), 5, d) && d.outdoorFanRpm == 7, "neither check byte");
  expect(!parseGroup(hx(G5_RX), 1, d) && !parseGroup(hx(G1_RX), 7, d), "the reply of another group");
  expect(!parseGroup(unitFrame(2, data), 5, d), "not a query reply");
  expect(!parseGroup(unitFrame(3, {0xC1, 0x21, 1, 0x45, 0, 0, 0, 0, 0, 0}), 5, d), "too short for the fields");
  expect(!parseGroup(unitFrame(3, {0xC1, 0x21, 1, 0x42, 105}), 2, d), "group 2 too short");
  for (const auto &t : GROUP_TX) expect(!parseGroup(hx(t.tx), t.group, d), "the query is not its own reply");
}

// Short frames as the unit would send them, with a real message id between the fields and the check byte: no field is
// read from the id or from the check byte.
static const uint8_t SHORT_ID = 0x5A;
static Bytes withId(Bytes data, size_t fields) {
  data.resize(fields);
  data.push_back(SHORT_ID);
  return unitFrame(3, data);
}

static void testShortFrames() {
  const Bytes status = {0xC0, 1, 0x48, 0x50, 0, 0, 0, 0x3C, 0x80, 0, 0, 0x65, 0x28, 0x20, 0x70, 0, 7, 0, 0, 55};
  MideaStatus s;
  auto parse = [&s, &status](size_t fields) {
    const Bytes f = withId(status, fields);
    return mideaParseStatus(f.data(), f.size(), s);
  };
  expect(!parse(10), "status without byte 10: not a status, the id is not read as it");
  expect(parse(11) && std::isnan(s.indoor) && std::isnan(s.outdoor), "id in the place of d[11]: no temperature");
  expect(parse(12) && !std::isnan(s.indoor) && std::isnan(s.outdoor), "id in the place of d[12]: indoor only");
  expect(parse(13) && s.filterAlert < 0 && s.target == 24.0f, "id in the place of d[13]: no filter alert, no degrees");
  expect(parse(14) && s.filterAlert == 1 && s.display < 0, "id in the place of d[14]: no display");
  expect(parse(16) && s.display == 0 && s.error < 0, "id in the place of d[16]: no error code");
  ClimateState st = {};
  const Bytes noError = withId(status, 16);
  expect(mideaDecodeStatus(noError.data(), noError.size(), st) && !st.errorKnown && st.error == 0,
         "id in the place of d[16]: error unknown");
  expect(parse(17) && s.error == 7 && s.targetHumidity < 0, "d[16] before the id: read");
  expect(parse(19) && s.targetHumidity < 0, "id in the place of d[19]: no target humidity");
  expect(parse(20) && s.targetHumidity == 55, "d[19] before the id: read");

  static const struct { uint8_t group; size_t last; } GROUPS[] = {{1, 14}, {2, 5}, {5, 10}, {7, 11}};
  for (const auto &g : GROUPS) {
    Bytes data(g.last + 1, 1);
    data[0] = 0xC1;
    data[1] = 0x21;
    data[3] = static_cast<uint8_t>(0x40 | g.group);
    MideaGroupData d = {};
    expect(parseGroup(withId(data, g.last + 1), g.group, d), "group reply with every byte before the id");
    d = MideaGroupData{};
    expect(!parseGroup(withId(data, g.last), g.group, d) && !d.compressorHz && !d.indoorFanRpm && !d.outdoorFanRpm &&
               !d.outdoorPowerW,
           "group reply with the id in the place of its last byte: not taken");
  }
}

static UnitReadings readings() {
  UnitReadings r;
  mideaProtocol().readings(r);
  return r;
}
static bool noReadings() {
  const UnitReadings r = readings();
  return std::isnan(r.coilIndoor) && std::isnan(r.coilOutdoor) && std::isnan(r.discharge) && r.compressorHz < 0 &&
         r.compressorTargetHz < 0 && r.compressorAmps < 0 && r.supplyVolts < 0 && r.outdoorFanRpm < 0 &&
         r.outdoorPowerW < 0 && r.indoorFanRpm < 0 && r.indoorFanTargetRpm < 0 && r.humidity < 0 && r.defrost < 0;
}
static bool noStatusExtras() {
  const UnitReadings r = readings();
  return r.display < 0 && r.followMe < 0 && r.filterAlert < 0 && r.targetHumidity < 0;
}
// The group queries among the next n frames, the unit answering what it answers; asked[g] counts group g.
static void countGroups(int n, int (&asked)[8]) {
  memset(asked, 0, sizeof(asked));
  for (int i = 0; i < n; i++) {
    Bytes f = step();
    for (uint8_t g : MIDEA_GROUPS)
      if (isGroup(f, g)) {
        asked[g]++;
        expect(f[MIDEA_OFS_PROTOCOL] == 0, "group query with protocol byte 0, as captured");
      }
    answer(f);
  }
}

static void testGroupDriver() {
  AcProtocol &p = mideaProtocol();
  String err;
  ClimateCommand warm;
  warm.target = 22.0f;
  int asked[8];

  // Nothing before a status and the capabilities.
  unit = Unit();
  p.begin();
  fromAc.clear();
  run();
  for (int i = 0; i < 2; i++) expect(!isAnyGroup(step()), "no group query without a status");
  p.end();

  bringUpRead(true);
  countGroups(60, asked);
  expect(asked[1] >= 1 && asked[2] >= 1 && asked[5] >= 1 && asked[7] >= 1, "every group asked");
  const UnitReadings r = readings();
  expect(near(r.coilIndoor, 28.0f) && near(r.coilOutdoor, 21.5f) && near(r.discharge, 37.0f) && r.compressorHz == 0 &&
             r.compressorTargetHz == 0 && r.compressorAmps == 1 && r.supplyVolts == 247 && r.outdoorFanRpm == 0 &&
             r.outdoorPowerW == 5,
         "readings from groups 1, 5 and 7");
  expect(r.indoorFanRpm == 840 && r.indoorFanTargetRpm == 840 && r.defrost == 0 && r.humidity < 0,
         "indoor fan and defrost; no humidity from a unit without the sensor");
  // The captured capability replies list no filter reminder and humidity with value 0.
  expect(r.display == 1 && r.followMe == 0 && r.filterAlert < 0 && r.targetHumidity < 0, "status extras");
  expect(p.state().errorKnown && p.state().error == 0, "Midea: error code 0 read from the status");
  p.begin();
  expect(noReadings(), "begin() forgets the readings");
  p.end();

  // A unit that does not answer: the link stays, commands are taken, three misses end the group.
  bringUpRead(true);
  unit.groups = false;
  int total[8] = {};
  for (int i = 0; i < 30; i++) {
    countGroups(10, asked);
    for (uint8_t g : MIDEA_GROUPS) total[g] += asked[g];
    expect(p.linkUp(), "a silent group keeps the link");
  }
  expect(total[1] == 3 && total[2] == 3 && total[5] == 3 && total[7] == 3, "three queries each, then none");
  expect(noReadings(), "nothing read");
  expect(p.apply(warm, err) && isSet(next()), "commands still go out");
  // A lost link asks them again.
  fake_ms += 20000;
  run();
  unit.groups = true;
  countGroups(80, asked);
  expect(asked[1] >= 1 && asked[5] >= 1 && asked[7] >= 1 && !noReadings(), "asked again after a link loss");
  fake_ms += 20000;
  run();
  expect(noReadings() && noStatusExtras() && !p.state().errorKnown, "a lost link forgets the readings");
  p.end();
  expect(noReadings(), "end() leaves none");

  // A unit that answers all but group 2: no indoor fan speed, the rest stays and so does the link.
  bringUpRead(true);
  for (int i = 0; i < 300; i++) {
    Bytes f = step();
    if (!isGroup(f, 2)) answer(f);
    if (!p.linkUp()) break;
  }
  expect(p.linkUp(), "group 2 silent: the link stays");
  expect(readings().indoorFanRpm < 0 && readings().indoorFanTargetRpm < 0 && readings().compressorHz == 0 &&
             readings().defrost == 0,
         "group 2 silent: no indoor fan speed, the other groups are read");
  p.end();

  // Three misses in a row drop the values that were there.
  bringUpRead(true);
  countGroups(60, asked);
  unit.groups = false;
  countGroups(60, asked);
  expect(!noReadings(), "one missed round keeps them");
  countGroups(120, asked);
  expect(noReadings(), "three missed rounds leave them out");
  p.end();

  // Listen only and a bridge client: no group query, and the values age out while the link stays up.
  for (int pause = 0; pause < 2; pause++) {
    bringUpRead(true);
    countGroups(60, asked);
    if (pause) p.setPaused(true);
    else p.setListenOnly(true);
    sent.clear();
    for (int i = 0; i < 135; i++) {
      feedBytes(unit.status());
      fake_ms += 1000;
      run();
      if (i == 60) expect(!noReadings(), "values kept while young");
    }
    expect(sent.empty(), "nothing is sent");
    expect(p.linkUp() && noReadings(), "old values are left out");
    expect(!noStatusExtras() && p.state().errorKnown, "statuses that still arrive keep their fields current");
    for (int i = 0; i < 160; i++) {  // bytes that are no status keep the link
      feed(UNIT_63);
      fake_ms += 1000;
      run();
    }
    expect(p.linkUp() && noStatusExtras() && !p.state().errorKnown, "an old status is not served as current");
    p.setPaused(false);
    p.setListenOnly(false);
    p.end();
  }

  // While a self clean runs every property slot reads 0x0039: no group query.
  bringUpRead(false);
  unit.clean = 1;
  for (int i = 0; i < 4; i++) answer(next());
  expect(p.selfCleanRunning() == 1, "cleaning");
  countGroups(60, asked);
  expect(!asked[1] && !asked[5] && !asked[7], "no group query while cleaning");
  p.end();

  // With TX looped to RX the query comes back: it ends nothing and reads nothing.
  bringUpRead(true);
  Bytes f;
  for (int i = 0; i < 80 && !isAnyGroup(f); i++) {
    answer(f);
    f = step();
  }
  expect(isAnyGroup(f), "a group query on the wire");
  feedBytes(f);
  expect(noReadings() && p.linkUp(), "the echo is not a reply");
  fake_ms += 600;  // past the echo window of the driver: the parser refuses it as well
  feedBytes(f);
  expect(noReadings(), "a late echo is not a reply");
  // Nor does another group's reply end it.
  feedBytes(hx(isGroup(f, 1) ? G7_RX : G1_RX));
  expect(noReadings(), "the reply of a group not asked is ignored");
  p.end();
}

// Answers as the unit does until group g is asked, and that query with reply.
static void answerGroup(uint8_t g, const Bytes &reply) {
  for (int i = 0; i < 200; i++) {
    Bytes f = step();
    if (isGroup(f, g)) {
      feedBytes(reply);
      return;
    }
    answer(f);
  }
  expect(false, "the group was asked");
}

// A group 1 reply filled with zeros proves no temperature and no voltage; the compressor's zeros are idle values.
static void testZeroGroup() {
  const Bytes zeros = unitFrame(3, {0xC1, 0x21, 1, 0x41, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, SHORT_ID});
  MideaGroupData d = {};
  expect(parseGroup(zeros, 1, d) && std::isnan(d.coilIndoor) && std::isnan(d.coilOutdoor) && std::isnan(d.discharge) &&
             d.supplyVolts == 0,
         "zero-filled group 1: no temperature");
  AcProtocol &p = mideaProtocol();
  unit = Unit();
  bringUpRead(true);
  answerGroup(1, zeros);
  const UnitReadings r = readings();
  expect(std::isnan(r.coilIndoor) && std::isnan(r.coilOutdoor) && std::isnan(r.discharge) && r.supplyVolts < 0,
         "zero-filled group 1: no temperature and no voltage served");
  expect(r.compressorHz == 0 && r.compressorTargetHz == 0 && r.compressorAmps == 0,
         "zero-filled group 1: the compressor is idle");
  p.end();

  // Humidity is a percentage: 0 is no sensor, above 100 is no reading.
  static const struct { uint8_t raw; int served; } HUMIDITY[] = {{0, -1}, {1, 1}, {100, 100}, {101, -1}, {255, -1}};
  for (const auto &h : HUMIDITY) {
    unit = Unit();
    bringUpRead(true);
    answerGroup(5, unitFrame(3, {0xC1, 0x21, 1, 0x45, h.raw, 0, 0, 0, 0, 0, 0, SHORT_ID}));
    expect(readings().humidity == h.served, "humidity 1..100 only");
    p.end();
  }
}

// The further fields of the 0xC0 status, from the MRCOOL's captured reply (measured on an MRCOOL unit, 2026-12-28).
static void testStatusExtras() {
  static const char *CAPTURED =
      "AA 23 AC 00 00 00 00 00 02 03 C0 01 98 50 7F 7F 00 00 00 00 04 68 50 0C 00 14 00 00 00 00 00 00 00 10 BF DA";
  const Bytes c = hx(CAPTURED);
  MideaStatus s;
  expect(mideaParseStatus(c.data(), c.size(), s) && s.error == 0 && s.filterAlert == 0 && s.display == 1 &&
             s.followMe == 0 && s.targetHumidity == 0,
         "captured status: error 0, no filter alert, display on, Follow-Me off");
  ClimateState st = {};
  expect(mideaDecodeStatus(c.data(), c.size(), st) && st.errorKnown && st.error == 0, "captured status: error 0 known");

  // Every field set, then the display off.
  Bytes d = {0xC0, 1, 0x48, 0x50, 0, 0, 0, 0x3C, 0x80, 0, 0, 0x65, 0x28, 0x20, 0x70, 0, 7, 0, 0, 55, 0, 0, 0, 0};
  Bytes f = unitFrame(3, d);
  expect(mideaParseStatus(f.data(), f.size(), s) && s.error == 7 && s.filterAlert == 1 && s.display == 0 &&
             s.followMe == 1 && s.targetHumidity == 55,
         "status: every further field");

  // A status that ends before d[16]: no error code.
  d.resize(16);
  f = unitFrame(3, d);
  st = ClimateState{};
  expect(mideaParseStatus(f.data(), f.size(), s) && s.error < 0 && s.targetHumidity < 0, "short status: no error code");
  expect(mideaDecodeStatus(f.data(), f.size(), st) && !st.errorKnown, "short status: error unknown");

  // Served only with the capability: a record of value 1 for the filter reminder, 2 for a humidity that can be set.
  AcProtocol &p = mideaProtocol();
  unit = Unit();
  bringUpRead(true);
  feedBytes(c);
  expect(readings().filterAlert < 0 && readings().targetHumidity < 0, "no capability: neither is served");
  feedBytes(unitFrame(3, {0xB5, 2, 0x17, 0x02, 1, 1, 0x1F, 0x02, 1, 2, 0, 0, 0, 0}));
  expect(readings().filterAlert == 0 && readings().targetHumidity < 0, "with both capabilities: a target of 0 is none");
  feedBytes(unitFrame(3, {0xC0, 1, 0x48, 0x50, 0, 0, 0, 0x3C, 0, 0, 0, 0x65, 0x28, 0, 0, 0, 0, 0, 0, 55, SHORT_ID}));
  expect(readings().targetHumidity == 55, "with both capabilities: served");
  feedBytes(unitFrame(3, {0xB5, 2, 0x17, 0x02, 1, 0, 0x1F, 0x02, 1, 0, 0, 0, 0, 0}));
  expect(readings().filterAlert < 0 && readings().targetHumidity < 0, "records of value 0: not served");
  p.end();
}

int main() {
  testFrames();
  testGroupFrames();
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
  testDroppedPreset();
  testPropertyFrames();
  testPropertyReading();
  testSelfClean();
  testCleanStartCommand();
  testBreezeAndAngles();
  testExclusions();
  testIonizer();
  testNoProperties();
  testFurtherCapabilities();
  testCapturedUnitUnchanged();
  testFurtherWrites();
  testFurtherPacking();
  testFurtherModes();
  testFurtherRestore();
  testFurtherDocuments();
  testDocuments();
  testScheduledRestore();
  testReviewFindings();
  testRound2Findings();
  testScheduled();  // the query message id grows over the whole run: nothing below here depends on it
  testGroupDriver();
  testShortFrames();
  testZeroGroup();
  testStatusExtras();
  testCommandIdentity();
  testPairs();
  printf("midea: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
