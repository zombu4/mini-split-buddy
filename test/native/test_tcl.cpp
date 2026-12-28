// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of src/proto/tcl_frame.cpp and src/proto/proto_tcl.cpp.
//
// Status frames: recorded from a unit, captures/2026-12-15-B-heat-presets.jsonl of Kannix2005/esphome-tcl-ac (MIT
// license), lines 10, 26, 34 and 63; the off and wrong-byte variants are those frames with single bytes changed and
// the XOR recomputed. Set frames: from an independent oracle script kept outside this repository, which builds them
// from the byte layout of I-am-nightingale/tclac components/tclac/tclac.cpp:319-641 and PROTOCOL.md of the first
// source. Build and run: sh test/native/run.sh
#include "acaux.h"
#include "acuart.h"
#include "api_core.h"
#include "bridge.h"
#include "config.h"
#include "proto/proto_tcl.h"
#include "proto/tcl_frame.h"
#include <vector>

uint32_t fake_ms = 1000;
EspStub ESP;
Config cfg;  // for acaux.cpp, linked here for its CRC

// ---- UART stub: a byte queue from the "unit" and a capture of what the module sends.
static std::vector<uint8_t> fromAc, sent;
bool acUartActive() { return true; }
static bool canSend = true;  // false: a receive-only wiring
bool acUartCanSend() { return canSend; }
int acUartAvailable() { return (int)fromAc.size(); }
int acUartRead() { if (fromAc.empty()) return -1; int b = fromAc.front(); fromAc.erase(fromAc.begin()); return b; }
size_t acUartWrite(const uint8_t *b, size_t n) { sent.insert(sent.end(), b, b + n); return n; }
void acUartFlush() {}
void bridgeForward(uint8_t) {}

static int fails = 0, checks = 0;
static void expect(bool ok, const char *what) { checks++; if (!ok) { fails++; printf("FAIL: %s\n", what); } }
static std::vector<uint8_t> hx(const char *s) {
  std::vector<uint8_t> v; unsigned x; int n;
  while (sscanf(s, " %2x%n", &x, &n) == 1) { v.push_back((uint8_t)x); s += n; }
  return v;
}
static bool sentIs(const char *h) {
  bool ok = sent == hx(h);
  if (!ok) { printf("  sent:"); for (auto b : sent) printf(" %02X", b); printf("\n  want: %s\n", h); }
  sent.clear();
  return ok;
}
static void feed(const char *h) { auto v = hx(h); fromAc.insert(fromAc.end(), v.begin(), v.end()); }
static void run(int n = 1) { for (int i = 0; i < n; i++) { tclProtocol().loop(); fake_ms += 1; } }
static void after(uint32_t ms) { fake_ms += ms; run(); }

static const char *QUERY = "BB 00 01 04 02 01 00 BD";
// Recorded: on, heat, 24 C, fan auto, louvers fixed at 5, room 22 C, outdoor 9 C.
static const char *HEAT24 =
    "BB 01 00 03 37 04 00 14 88 00 00 00 00 00 00 00 00 69 23 08 00 00 00 00 00 00 00 00 00 20 66 FF 42 00 50 1D "
    "1D 1B 00 00 80 00 00 00 00 E7 00 00 00 54 40 05 05 00 00 7A 00 00 00 00 ED";
static const char *HEAT16 =
    "BB 01 00 03 37 04 00 14 80 00 00 00 00 00 00 00 00 69 03 88 00 00 00 00 00 00 00 00 00 20 69 FF 42 00 00 1D "
    "1D 1B 1E 16 CA 00 00 00 00 E7 00 00 00 54 40 05 05 00 00 7A 00 00 00 00 58";
static const char *HEAT31 =
    "BB 01 00 03 37 04 00 14 8F 00 00 00 00 00 00 00 00 69 03 88 00 00 00 00 00 00 00 00 00 20 69 FF 42 00 00 1D "
    "1B 1F 2A 2C CA 00 00 00 00 E6 01 00 00 54 40 05 05 00 00 7A 00 00 00 00 5B";
static const char *TURBO =
    "BB 01 00 03 37 04 00 94 88 00 00 00 00 00 00 00 00 69 23 88 00 00 00 00 00 00 00 00 00 20 6B FF 42 00 00 1D "
    "18 2A 53 34 CA 00 00 00 00 E5 02 00 00 54 40 05 05 00 00 7A 00 00 00 00 A9";
// HEAT24 with one byte changed.
static const char *OFF =
    "BB 01 00 03 37 04 00 00 88 00 00 00 00 00 00 00 00 69 23 08 00 00 00 00 00 00 00 00 00 20 66 FF 42 00 50 1D "
    "1D 1B 00 00 80 00 00 00 00 E7 00 00 00 54 40 05 05 00 00 7A 00 00 00 00 F9";
static const char *WRONG_DIR =  // direction bytes 00 00
    "BB 00 00 03 37 04 00 14 88 00 00 00 00 00 00 00 00 69 23 08 00 00 00 00 00 00 00 00 00 20 66 FF 42 00 50 1D "
    "1D 1B 00 00 80 00 00 00 00 E7 00 00 00 54 40 05 05 00 00 7A 00 00 00 00 EC";
static const char *CMD05 =
    "BB 01 00 05 37 04 00 14 88 00 00 00 00 00 00 00 00 69 23 08 00 00 00 00 00 00 00 00 00 20 66 FF 42 00 50 1D "
    "1D 1B 00 00 80 00 00 00 00 E7 00 00 00 54 40 05 05 00 00 7A 00 00 00 00 EB";
static const char *BAD_MODE =  // mode value 15
    "BB 01 00 03 37 04 00 1F 88 00 00 00 00 00 00 00 00 69 23 08 00 00 00 00 00 00 00 00 00 20 66 FF 42 00 50 1D "
    "1D 1B 00 00 80 00 00 00 00 E7 00 00 00 54 40 05 05 00 00 7A 00 00 00 00 E6";
// Set frames from HEAT24 (from OFF for SET_ON).
static const char *SET_COOL22 =
    "BB 00 01 03 20 03 01 04 03 09 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 05 05 00 00 00 94";
static const char *SET_FAN_SWING =
    "BB 00 01 03 20 03 01 04 01 07 3F 08 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 0D 0D 00 00 00 AF";
static const char *SET_OFF =
    "BB 00 01 03 20 03 01 00 00 07 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 05 05 00 00 00 9D";
static const char *SET_ECO =
    "BB 00 01 03 20 03 01 84 01 07 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 05 05 00 00 00 18";
static const char *SET_16 =
    "BB 00 01 03 20 03 01 04 01 0F 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 05 05 00 00 00 90";
static const char *SET_31 =
    "BB 00 01 03 20 03 01 04 01 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 05 05 00 00 00 9F";
static const char *SET_TURBO =
    "BB 00 01 03 20 03 01 04 41 07 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 05 05 00 00 00 D8";
static const char *SET_ON =
    "BB 00 01 03 20 03 01 44 03 07 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 05 05 00 00 00 DA";

static bool valid(const char *h) { auto v = hx(h); return tclFrameValid(v.data(), v.size()); }

static void testFrames() {
  uint8_t f[TCL_SET_LEN];
  // tcl_probe_bytes
  size_t n = tclProtocol().probe(f, sizeof(f));
  expect(std::vector<uint8_t>(f, f + n) == hx(QUERY), "tcl_probe_bytes");
  expect(tclProtocol().probe(f, 7) == 0, "probe needs 8 bytes");

  expect(valid(HEAT24) && valid(HEAT16) && valid(HEAT31) && valid(TURBO) && valid(OFF), "recorded replies are valid");
  // aux_ping_not_tcl
  expect(!valid("BB 00 01 00 00 00 00 00 43 FF"), "aux_ping_not_tcl");
  expect(!valid(QUERY), "the dongle's own query is not a reply");
  expect(!valid(WRONG_DIR), "direction bytes are checked");
  auto bad = hx(HEAT24);
  bad.back() ^= 1;
  expect(!tclFrameValid(bad.data(), bad.size()), "XOR is checked");
  auto shortened = hx(HEAT24);
  expect(!tclFrameValid(shortened.data(), shortened.size() - 1), "length is checked");

  // tcl_reply_not_aux: the AUX check is a 16-bit sum over all but the last two bytes.
  auto r = hx(HEAT24);
  expect(r.size() == 61, "status reply is 61 bytes");
  uint16_t c = auxCrc(r.data(), r.size() - 2);
  expect(r[59] != (c >> 8) || r[60] != (c & 0xFF), "tcl_reply_not_aux");

  TclSettings s;
  float room = 0, outdoor = 0;
  auto v = hx(HEAT24);
  expect(tclParseStatus(v.data(), v.size(), s, room, outdoor), "parse status");
  expect(s.power && s.mode == CL_HEAT && s.target == 24 && s.fanStep == 0 && !s.turbo && !s.quiet && !s.swingV &&
             !s.swingH && s.vaneV == 5 && s.vaneH == 5,
         "status fields");
  expect(room == 22.0f && outdoor == 9.0f, "room and outdoor temperature");
  ClimateState st = {};
  expect(tclDecodeStatus(s, room, outdoor, st) && st.valid && st.mode == CL_HEAT && st.fan == CF_AUTO &&
             st.swing == CS_OFF && st.target == 24.0f,
         "neutral state");
  v = hx(TURBO);
  expect(tclParseStatus(v.data(), v.size(), s, room, outdoor) && s.turbo, "turbo bit");
  v = hx(OFF);
  expect(tclParseStatus(v.data(), v.size(), s, room, outdoor) && tclDecodeStatus(s, room, outdoor, st) &&
             st.mode == CL_OFF,
         "off");
  v = hx(CMD05);
  expect(!tclParseStatus(v.data(), v.size(), s, room, outdoor), "only command 03 and 04 are status frames");
  v = hx(BAD_MODE);
  expect(tclParseStatus(v.data(), v.size(), s, room, outdoor) && !tclDecodeStatus(s, room, outdoor, st) && !st.valid,
         "unknown mode");
}

// A fresh module with a status on the link and nothing pending.
static void restart(const char *status) {
  AcProtocol &p = tclProtocol();
  p.end();
  fromAc.clear();
  p.setListenOnly(false);
  p.begin();
  run();
  feed(status);
  run();
  sent.clear();
}

static void expectSet(const ClimateCommand &c, const char *frame, const char *what) {
  String err;
  restart(HEAT24);
  expect(tclProtocol().apply(c, err), what);
  run();
  expect(sentIs(frame), what);
}

static void testSet() {
  AcProtocol &p = tclProtocol();
  String err;
  ClimateCommand c;
  c.mode = CL_COOL;
  c.target = 22;
  expectSet(c, SET_COOL22, "cool 22");
  c = ClimateCommand();
  c.fan = CF_HIGH;
  c.swing = CS_BOTH;
  expectSet(c, SET_FAN_SWING, "fan high, swing both");
  c = ClimateCommand();
  c.mode = CL_OFF;
  expectSet(c, SET_OFF, "off");
  c = ClimateCommand();
  c.target = 16;
  expectSet(c, SET_16, "16 C");
  float lo = 0, hi = 0;
  tclProtocol().targetRange(CL_COOL, lo, hi);
  expect(lo == 16.0f && hi == 31.0f, "target range");
  c.target = 31;
  expectSet(c, SET_31, "31 C");
  c = ClimateCommand();
  c.fan = CF_TURBO;
  expectSet(c, SET_TURBO, "turbo");

  restart(HEAT24);
  c = ClimateCommand();
  c.target = 15;
  expect(!p.apply(c, err), "15 C refused");
  c.target = 32;
  expect(!p.apply(c, err), "32 C refused");
  c.target = 16.5f;
  expect(!p.apply(c, err), "half degrees refused");
  c.target = 24;  // what the unit is set to already
  expect(p.apply(c, err), "same set point accepted");
  run();
  expect(sent.empty(), "nothing to change, nothing sent");

  expect(p.applyExtra("eco", "on", err), "eco on");
  run();
  expect(sentIs(SET_ECO), "eco frame");
  expect(!p.applyExtra("nope", "on", err) && !p.applyExtra("eco", "maybe", err), "bad key or value");
  ExtraInfo info;
  for (const char *k : {"eco", "sleep", "health", "comfort"})
    expect(p.extraInfo(k, info) && info.kind == EX_BOOL && info.available, k);
  expect(!p.extraInfo("nope", info) && !p.extraInfo("last_error", info), "no description for other keys");

  restart(OFF);
  c = ClimateCommand();
  c.fan = CF_LOW;
  expect(!p.apply(c, err), "no fan speed while off");
  expect(!p.applyExtra("eco", "on", err), "no eco while off");
  c = ClimateCommand();
  c.mode = CL_COOL;
  c.target = 24;
  expect(p.apply(c, err), "switch on");
  run();
  expect(sentIs(SET_ON), "switching on restores the display");
}

static void testLink() {
  AcProtocol &p = tclProtocol();
  String err;
  ClimateCommand c;
  c.mode = CL_COOL;
  c.target = 22;

  p.end();
  fromAc.clear();
  sent.clear();
  p.setListenOnly(false);
  p.begin();
  expect(sent.empty(), "begin sends nothing");
  expect(!p.apply(c, err) && !p.linkUp() && !p.frameSeen(), "refused without a status");
  run();
  expect(sentIs(QUERY), "first poll at once");
  after(4990);
  expect(sent.empty(), "not yet");
  after(10);
  expect(sentIs(QUERY), "poll every 5 s");

  // A stray header start and junk before a reply are skipped; a partial frame is dropped after silence.
  feed("BB 12 BB 01 00 03 37");
  run();
  after(200);
  feed("00 FF BB");
  feed(HEAT24);
  run();
  expect(p.linkUp() && p.frameSeen() && p.state().valid && p.state().ms != 0, "resynchronised");
  sent.clear();

  // Set command: repeated twice without an answer, then dropped and a poll sent.
  expect(p.apply(c, err), "accepted");
  run();
  expect(sentIs(SET_COOL22), "set");
  after(1000);
  expect(sentIs(SET_COOL22), "second send");
  after(1000);
  expect(sentIs(SET_COOL22), "third send");
  after(1000);
  expect(sentIs(QUERY), "given up, poll");
  String extras;
  p.extrasJson(extras);
  expect(strstr(extras.c_str(), "no answer to the set command") != nullptr, "reason kept");

  // Link drop clears a queued command.
  restart(HEAT24);
  expect(p.apply(c, err), "queued");
  after(16000);
  expect(!p.linkUp() && !p.apply(c, err), "link down after 16 s");
  sent.clear();
  feed(HEAT24);
  run();
  expect(sent.empty(), "queued command was dropped");

  // Listen-only: nothing is sent, frames are still read, commands are refused.
  p.end();
  sent.clear();
  p.setListenOnly(true);
  p.begin();
  after(20000);
  feed(HEAT24);
  run();
  after(6000);
  expect(sent.empty() && p.frameSeen() && p.linkUp(), "listen only");
  expect(!p.apply(c, err) && !p.applyExtra("eco", "on", err), "refused while listening");
  p.setListenOnly(false);
  run();
  expect(sentIs(QUERY), "polls again");
}

// Receive-only wiring: a status is read, commands are refused and nothing is written.
static void testReceiveOnly() {
  AcProtocol &p = tclProtocol();
  String err;
  p.end();
  fromAc.clear();
  sent.clear();
  canSend = false;
  p.begin();
  feed(HEAT24);
  run();
  ClimateCommand c;
  c.mode = CL_COOL;
  expect(p.linkUp() && !p.apply(c, err) && !strcmp(err.c_str(), "no TX pin"), "command refused without TX");
  expect(!p.applyExtra("eco", "on", err) && !strcmp(err.c_str(), "no TX pin"), "extra refused without TX");
  after(6000);
  expect(sent.empty(), "nothing written without TX");
  canSend = true;
  p.end();
}

// The display, beeper, louver, swing range and fan step settings. Frames from the oracle, on HEAT24: byte 7 bit 0x40
// display (PROTO:99), bit 0x20 beeper (PROTO:100), bytes 32 / 33 the louvers (PROTO:132-135), byte 10 the fan value 6
// of status step 4 (PROTO:123).
static const char *SET_DISPLAY =
    "BB 00 01 03 20 03 01 44 01 07 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 05 05 00 00 00 D8";

static void testMoreSettings() {
  static const char *SET_BEEP_ECO =
      "BB 00 01 03 20 03 01 A4 01 07 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 05 05 00 00 00 38";
  static const char *SET_POS_V =
      "BB 00 01 03 20 03 01 04 01 07 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 02 05 00 00 00 9F";
  static const char *SET_POS_H =
      "BB 00 01 03 20 03 01 04 01 07 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 05 04 00 00 00 99";
  static const char *SET_RANGE_V =
      "BB 00 01 03 20 03 01 04 01 07 38 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 15 05 00 00 00 B0";
  static const char *SET_RANGE_H =
      "BB 00 01 03 20 03 01 04 01 07 00 08 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 05 25 00 00 00 B0";
  static const char *SET_STEP =
      "BB 00 01 03 20 03 01 04 01 07 06 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 05 05 00 00 00 9E";
  AcProtocol &p = tclProtocol();
  String err, ex;
  ExtraInfo info;
  p.setListenOnly(false);
  restart(HEAT24);
  p.extrasJson(ex);
  expect(strstr(ex.c_str(), "\"display\":false,\"beeper\":false,\"vertical_louver\":5,\"horizontal_louver\":5,"
                            "\"vertical_swing_range\":0,\"horizontal_swing_range\":0,\"fan_step\":0") != nullptr,
         "settings reported");
  for (const char *k : {"display", "beeper"})
    expect(p.extraInfo(k, info) && info.kind == EX_BOOL && info.available, k);
  // Every option of every choice is taken; a range with its swing on.
  for (const char *k : {"vertical_louver", "horizontal_louver", "vertical_swing_range", "horizontal_swing_range",
                        "fan_step"}) {
    expect(p.extraInfo(k, info) && info.kind == EX_CHOICE && info.available && info.options && info.labels, k);
    if (!info.options) continue;
    for (size_t i = 0; info.options[i]; i++) {
      restart(HEAT24);
      ClimateCommand swing;
      swing.swing = CS_BOTH;
      expect(p.apply(swing, err) && p.applyExtra(k, info.options[i], err), info.options[i]);
    }
    expect(!p.applyExtra(k, "9", err) && !p.applyExtra(k, "", err), "value outside the options");
  }

  restart(HEAT24);
  expect(p.applyExtra("display", "on", err), "display on");
  run();
  expect(sentIs(SET_DISPLAY), "display frame");
  restart(HEAT24);
  expect(p.applyExtra("vertical_louver", "2", err), "vertical louver");
  run();
  expect(sentIs(SET_POS_V), "vertical louver frame");
  restart(HEAT24);
  expect(p.applyExtra("horizontal_louver", "4", err), "horizontal louver");
  run();
  expect(sentIs(SET_POS_H), "horizontal louver frame");
  restart(HEAT24);
  expect(!p.applyExtra("vertical_swing_range", "2", err), "no range without the swing");
  ClimateCommand c;
  c.swing = CS_VERTICAL;
  expect(p.apply(c, err) && p.applyExtra("vertical_swing_range", "2", err), "vertical range");
  run();
  expect(sentIs(SET_RANGE_V), "vertical range frame");
  restart(HEAT24);
  c.swing = CS_HORIZONTAL;
  expect(p.apply(c, err) && p.applyExtra("horizontal_swing_range", "4", err), "horizontal range");
  run();
  expect(sentIs(SET_RANGE_H), "horizontal range frame");
  restart(HEAT24);
  expect(p.applyExtra("fan_step", "4", err), "fan step");
  run();
  expect(sentIs(SET_STEP), "fan step frame");

  restart(HEAT24);
  expect(p.applyExtra("beeper", "on", err), "beeper on");
  run();
  expect(sent.empty(), "the beeper sends nothing by itself");
  expect(p.applyExtra("eco", "on", err), "eco with the beeper");
  run();
  expect(sentIs(SET_BEEP_ECO), "set frame asks for the beep");
  expect(p.applyExtra("beeper", "off", err), "beeper off");

  restart(OFF);
  expect(!p.applyExtra("display", "on", err) && !p.applyExtra("display", "off", err), "no display while off");
  expect(!p.applyExtra("fan_step", "1", err), "no fan step while off");
  expect(p.applyExtra("vertical_louver", "1", err), "louver while off");
}

static bool reports(const char *lastError) {
  String ex;
  tclProtocol().extrasJson(ex);
  return strstr(ex.c_str(), (std::string("\"last_error\":\"") + lastError + "\"").c_str()) != nullptr;
}

// What a later command replaces or makes pointless is reported as last_error when the set frame is made.
static void testDropped() {
  AcProtocol &p = tclProtocol();
  String err, ex;
  ClimateCommand off, low, swingV, swingOff;
  off.mode = CL_OFF;
  low.fan = CF_LOW;
  swingV.swing = CS_VERTICAL;
  swingOff.swing = CS_OFF;

  restart(HEAT24);
  expect(p.applyExtra("display", "on", err) && p.apply(off, err), "display, then off");
  expect(p.applyExtra("beeper", "off", err), "a later command of the same request");
  run();
  expect(sentIs(SET_OFF) && reports("display not sent, unit off"), "display dropped");

  restart(HEAT24);
  expect(p.applyExtra("fan_step", "4", err) && p.apply(off, err), "fan step, then off");
  run();
  expect(reports("fan_step not sent, unit off"), "fan step dropped");
  sent.clear();

  restart(HEAT24);
  expect(p.applyExtra("fan_step", "4", err) && p.apply(low, err), "fan step, then fan");
  run();
  expect(reports("fan_step not sent"), "fan step replaced");
  sent.clear();

  restart(HEAT24);
  expect(p.apply(low, err) && p.applyExtra("fan_step", "4", err), "fan, then fan step");
  run();
  expect(reports("fan speed not sent"), "fan replaced");
  sent.clear();

  restart(HEAT24);
  expect(p.apply(swingV, err) && p.applyExtra("vertical_swing_range", "2", err) && p.apply(swingOff, err),
         "range, then swing off");
  run();
  expect(reports("vertical_swing_range not sent"), "range dropped");
  sent.clear();

  // The display bit of a set frame is the one the unit reports, not an earlier request it did not follow.
  restart(HEAT24);  // display off
  expect(p.applyExtra("display", "on", err), "display on");
  run();
  expect(sentIs(SET_DISPLAY), "display frame");
  feed(HEAT24);  // still off
  run();
  expect(p.applyExtra("eco", "on", err), "eco");
  run();
  expect(sentIs(SET_ECO), "the refused display is not asked for again");

  ExtraInfo info;
  expect(p.extraInfo("display", info) && info.help && strstr(info.help, "switch to auto"), "display help");
  expect(p.extraInfo("eco", info) && !info.help, "no help for eco");
  restart(HEAT24);
  p.applyExtra("display", "on", err);
  p.apply(off, err);
  run();
  sent.clear();
  p.extrasJson(ex);
  const std::string j = apiCapabilitiesJson(&p, apiExtras(ex.c_str()));
  expect(j.find("\"help\":\"Some TCL units switch to auto") != std::string::npos, "help in the capabilities");
  expect(j.size() + 64 <= API_CAPABILITIES_RESERVE, "the capabilities fit the reserve");
  printf("  tcl capabilities: %u bytes\n", static_cast<unsigned>(j.size()));
}

int main() {
  testDropped();
  testFrames();
  testSet();
  testLink();
  testReceiveOnly();
  testMoreSettings();
  printf("tcl: %d checks, %d failures\n", checks, fails);
  return fails ? 1 : 0;
}
