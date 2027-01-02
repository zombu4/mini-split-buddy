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
#include "pairs.h"
#include "tpl_dump.h"
#include <utility>
#include <vector>

// The registry creates one module at a time; this file tests one and keeps it.
static AcProtocol &tclProtocol() {
  static AcProtocol *module = tclModule.create();
  return *module;
}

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
  // Whole degrees: a value between them (a system set to Fahrenheit sends 72 F as 22.22) is rounded first.
  // The frame of the whole degree, then the same from the converted value.
  for (const auto &v : {std::make_pair(22.0f, 22.2222f), std::make_pair(23.0f, 23.3333f)}) {
    restart(HEAT24);
    c.target = v.first;
    expect(p.apply(c, err), "whole degree");
    run();
    const std::vector<uint8_t> whole = sent;
    restart(HEAT24);
    c.target = v.second;
    expect(p.apply(c, err), "Fahrenheit value taken");
    run();
    expect(!whole.empty() && sent == whole, "sent as the whole degree");
    sent.clear();
  }
  restart(HEAT24);
  tplDumpModule(p);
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

// What a later command replaces or rules out is
// named in replaced_keys and leaves no text; what only the unit's own state keeps out of a frame stays a last_error.
struct Cmd {
  const char *key, *value;
};
static bool give(const Cmd &c) {
  AcProtocol &p = tclProtocol();
  String err;
  ClimateCommand n;
  const std::string k = c.key, v = c.value;
  if (k == "mode") n.mode = v == "off" ? CL_OFF : CL_COOL;
  else if (k == "fan") n.fan = CF_LOW;
  else if (k == "swing") n.swing = v == "off" ? CS_OFF : v == "vertical" ? CS_VERTICAL : CS_HORIZONTAL;
  else return p.applyExtra(c.key, c.value, err);
  return p.apply(n, err);
}
static std::vector<uint8_t> frameFor(const std::vector<Cmd> &cmds, const char *what) {
  restart(HEAT24);
  for (const Cmd &c : cmds) expect(give(c), what);
  run();
  std::vector<uint8_t> f = sent;
  sent.clear();
  return f;
}
static void testDropped() {
  AcProtocol &p = tclProtocol();
  String err, ex;
  ClimateCommand off, swingV;
  off.mode = CL_OFF;
  swingV.swing = CS_VERTICAL;
  struct Case {
    const char *what;
    std::vector<Cmd> cmds, stand;
    uint32_t gone;
  };
  const std::vector<Case> cases = {
      {"T1 fan step, then fan", {{"fan_step", "4"}, {"fan", "low"}}, {{"fan", "low"}}, keyBit(AK_FAN_STEP)},
      {"T2 fan, then fan step", {{"fan", "low"}, {"fan_step", "4"}}, {{"fan_step", "4"}}, keyBit(AK_FAN)},
      {"T3 display, off", {{"display", "on"}, {"mode", "off"}}, {{"mode", "off"}}, keyBit(AK_DISPLAY)},
      {"T3 fan step, off", {{"fan_step", "4"}, {"mode", "off"}}, {{"mode", "off"}}, keyBit(AK_FAN_STEP)},
      {"T3 fan, off", {{"fan", "low"}, {"mode", "off"}}, {{"mode", "off"}}, keyBit(AK_FAN)},
      {"T3 eco, off", {{"eco", "on"}, {"mode", "off"}}, {{"mode", "off"}}, keyBit(AK_ECO)},
      {"T3 sleep, off", {{"sleep", "on"}, {"mode", "off"}}, {{"mode", "off"}}, keyBit(AK_SLEEP)},
      {"T3 health, off", {{"health", "on"}, {"mode", "off"}}, {{"mode", "off"}}, keyBit(AK_HEALTH)},
      {"T3 comfort, off", {{"comfort", "on"}, {"mode", "off"}}, {{"mode", "off"}}, keyBit(AK_COMFORT)},
      {"T4 vertical range, swing off", {{"swing", "vertical"}, {"vertical_swing_range", "2"}, {"swing", "off"}},
       {{"swing", "off"}}, keyBit(AK_VERTICAL_SWING_RANGE)},
      {"T4 horizontal range, swing off", {{"swing", "horizontal"}, {"horizontal_swing_range", "4"}, {"swing", "off"}},
       {{"swing", "off"}}, keyBit(AK_HORIZONTAL_SWING_RANGE)},
      {"Q5 fan step, fan, fan step", {{"fan_step", "4"}, {"fan", "low"}, {"fan_step", "4"}}, {{"fan_step", "4"}},
       keyBit(AK_FAN)},
  };
  for (const Case &c : cases) {
    const std::vector<uint8_t> want = frameFor(c.stand, c.what);
    const std::vector<uint8_t> got = frameFor(c.cmds, c.what);
    expect(got == want, c.what);
    expect(p.failedKeys() == c.gone && p.replacedKeys() == c.gone, c.what);
    p.extrasJson(ex);
    expect(!strstr(ex.c_str(), "last_error"), c.what);
  }
  expect(give({"fan", "low"}) && p.replacedKeys() == 0, "a newer command clears it");

  // Left out because of what the unit reports: a last_error, and no replacement.
  restart(HEAT24);
  expect(p.applyExtra("display", "on", err) && p.applyExtra("beeper", "off", err), "display, a later command");
  feed(OFF);
  run(3);
  expect(reports("display not sent, unit off"), "display dropped");
  expect(p.failedKeys() == keyBit(AK_DISPLAY) && p.replacedKeys() == 0, "display: not replaced");
  sent.clear();

  restart(HEAT24);
  expect(p.applyExtra("display", "on", err) && p.apply(off, err), "display, then off");
  run();
  expect(sentIs(SET_OFF), "off without the display");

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
  expect(j.find("\"clean_command\":false") != std::string::npos, "no clean_start offered");
  expect(!p.startSelfClean(err) && !strcmp(err.c_str(), "not supported"), "clean_start refused");
  printf("  tcl capabilities: %u bytes\n", static_cast<unsigned>(j.size()));
}

// busy() and failedKeys() of this module.
static void testCommandKeys() {
  AcProtocol &p = tclProtocol();
  String err;
  ClimateCommand cool, off, low;
  cool.mode = CL_COOL;
  cool.target = 22;
  off.mode = CL_OFF;
  low.fan = CF_LOW;

  restart(HEAT24);
  expect(!p.busy() && p.failedKeys() == 0, "keys: nothing at the start");
  expect(p.apply(cool, err) && p.busy(), "keys: queued is busy");
  run();
  sent.clear();
  expect(p.busy(), "keys: on the wire is busy");
  feed(HEAT24);
  run();
  expect(!p.busy() && p.failedKeys() == 0, "keys: finished by the status");

  restart(HEAT24);
  expect(p.apply(cool, err), "keys: unanswered");
  run();
  for (int i = 0; i < 3; i++) after(1000);
  expect(!p.busy() && p.failedKeys() == (keyBit(AK_MODE) | keyBit(AK_TARGET)), "keys: unanswered set names both");
  expect(p.applyExtra("eco", "on", err) && p.failedKeys() == (keyBit(AK_MODE) | keyBit(AK_TARGET)),
         "keys: another setting keeps them");
  expect(p.apply(cool, err) && p.failedKeys() == 0, "keys: a newer command clears them");

  restart(HEAT24);
  expect(p.applyExtra("display", "on", err) && p.applyExtra("fan_step", "4", err) && p.apply(off, err), "keys: off");
  run();
  expect(p.failedKeys() == (keyBit(AK_DISPLAY) | keyBit(AK_FAN_STEP)), "keys: both settings of an off unit");

  restart(HEAT24);
  expect(p.apply(low, err) && p.applyExtra("fan_step", "4", err) && p.failedKeys() == keyBit(AK_FAN),
         "keys: fan replaced by a step");
  expect(p.apply(low, err) && p.failedKeys() == keyBit(AK_FAN_STEP), "keys: and the other way round");

  restart(HEAT24);
  expect(p.apply(cool, err), "keys: pause");
  p.setPaused(true);
  expect(!p.busy() && p.failedKeys() == (keyBit(AK_MODE) | keyBit(AK_TARGET)), "keys: dropped by the pause");
  p.setPaused(false);

  restart(HEAT24);
  expect(p.apply(cool, err), "keys: link");
  run();
  sent.clear();
  after(16000);
  expect(!p.busy() && p.failedKeys() == (keyBit(AK_MODE) | keyBit(AK_TARGET)), "keys: dropped with the link");
  p.end();
}

// Round 16 review V8: the frame's commands finish with its answer while newer ones wait.
static void testStream() {
  auto wait = [](uint32_t ms) { after(ms); };
  AcProtocol &p = tclProtocol();
  String err;
  ClimateCommand a, b;
  a.target = 22;
  b.target = 23;
  restart(HEAT24);
  CommandSeq q;
  q.start(300);
  auto post = [&]() {
    const uint16_t n = q.take();
    p.numbered(n);
    q.poll(&p);
    return n;
  };
  expect(p.apply(a, err), "stream: first");
  uint16_t before = post();
  run();
  for (int i = 0; i < 3; i++) {
    expect(p.apply(i % 2 ? a : b, err), "stream: the next one while a frame is out");
    const uint16_t newer = post();
    expect(q.done != before, "stream: not finished before its answer");
    feed(HEAT24);
    p.loop();
    q.poll(&p);
    expect(p.busy() && q.done == before, "stream: finished while the next is queued");
    before = newer;
    wait(1000);
  }
  feed(HEAT24);
  run();
  q.poll(&p);
  expect(!p.busy() && q.done == before, "stream: the last");
  p.end();
}

// ---- The command sequence test (pairs.h).
static bool giveItem(const PairItem &c) {
  AcProtocol &p = tclProtocol();
  String err;
  ClimateCommand n;
  const std::string &k = c.key, &v = c.value;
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
// Whether the set frame f holds the value of c (tclBuildSet, src/proto/tcl_frame.cpp: the byte numbers of its
// source, TCLAC tclac.cpp:319-641).
static bool holds(const uint8_t *f, const PairItem &c) {
  const std::string &k = c.key, &v = c.value;
  const bool power = f[7] & 0x04, quiet = f[8] & 0x80, turbo = f[8] & 0x40;
  static const uint8_t MODES[] = {8, 3, 2, 1, 7};  // auto, cool, dry, heat, fan
  if (k == "mode") {
    if (v == "off") return !power;
    const int m = v == "auto" ? 0 : v == "cool" ? 1 : v == "dry" ? 2 : v == "heat" ? 3 : 4;
    return power && (f[8] & 0x0F) == MODES[m];
  }
  static const uint8_t FANS[] = {0, 1, 3, 5, 6, 7};  // the set value of a status fan step
  if (k == "fan") {
    if (v == "turbo") return power && turbo;
    if (v == "quiet") return power && quiet;
    const int step = v == "auto" ? 0 : v == "low" ? 1 : v == "medium" ? 2 : 5;
    return power && !turbo && !quiet && (f[10] & 0x07) == FANS[step];
  }
  if (k == "fan_step") return power && !turbo && !quiet && (f[10] & 0x07) == FANS[atoi(v.c_str())];
  const bool swingV = f[10] & 0x38, swingH = f[11] & 0x08;
  if (k == "swing") return swingV == (v == "vertical" || v == "both") && swingH == (v == "horizontal" || v == "both");
  if (k == "target") return 31 - f[9] == atoi(v.c_str());
  if (k == "vertical_louver") return (f[32] & 0x07) == atoi(v.c_str());
  if (k == "horizontal_louver") return (f[33] & 0x07) == atoi(v.c_str());
  if (k == "vertical_swing_range") return swingV && ((f[32] & 0x18) >> 3) == atoi(v.c_str());
  if (k == "horizontal_swing_range") return swingH && ((f[33] & 0x38) >> 3) == atoi(v.c_str());
  if (k == "beeper") return ((f[7] & 0x20) != 0) == (v == "on");
  if (k == "display" && !power) return false;  // the frame of an off unit carries no display setting
  const bool on = k == "eco" ? f[7] & 0x80 : k == "display" ? f[7] & 0x40 : k == "health" ? f[8] & 0x20
                  : k == "comfort" ? f[8] & 0x10 : f[19] & 0x01;
  return on == (v == "on");
}
static void testPairs() {
  enum { COOL, FAN, HEAT, OFF };
  static const PairCase CASES[] = {
      // T1, T2: fan and fan_step are one setting, the newer one stands.
      {COOL, "fan_step=1 fan=low", "fan_step", "fan_step"},
      {COOL, "fan=low fan_step=1", "fan", "fan"},
      {COOL, "fan_step=4 fan=quiet", "fan_step", "fan_step"},
      {COOL, "fan=turbo fan_step=1", "fan", "fan"},
      // T3: the frame of an off unit carries no fan speed, display, eco, sleep, health or comfort.
      {COOL, "fan=low mode=off", "fan", "fan"},
      {COOL, "mode=off fan=low", nullptr, nullptr},
      {COOL, "fan_step=1 mode=off", "fan_step", "fan_step"},
      {COOL, "mode=off fan_step=1", nullptr, nullptr},
      {COOL, "display=off mode=off", "display", "display"},
      {COOL, "mode=off display=off", nullptr, nullptr},
      {COOL, "eco=on mode=off", "eco", "eco"},
      {COOL, "mode=off eco=on", nullptr, nullptr},
      {COOL, "sleep=on mode=off", "sleep", "sleep"},
      {COOL, "health=on mode=off", "health", "health"},
      {COOL, "comfort=on mode=off", "comfort", "comfort"},
      {COOL, "eco=off mode=off", "", ""},
      {COOL, "mode=off eco=off", "", ""},
      {COOL, "beeper=on mode=off", "", ""},
      // T4: a swing range needs the swing of its direction.
      {COOL, "vertical_swing_range=2 swing=vertical", nullptr, "vertical_swing_range=2"},
      {COOL, "swing=vertical vertical_swing_range=2", "", ""},
      {COOL, "swing=vertical vertical_swing_range=2 swing=off", "vertical_swing_range", "vertical_swing_range"},
      {COOL, "swing=both horizontal_swing_range=4 swing=vertical", "horizontal_swing_range", "horizontal_swing_range"},
      {COOL, "vertical_louver=3 swing=off", "", ""},
      // Own values taken back, three commands and fan first.
      {COOL, "eco=on eco=off", "", ""},
      {COOL, "fan=low fan_step=4 fan=high", "fan_step", "fan_step"},
      {COOL, "fan=low mode=off mode=cool", "fan", "fan"},
      {COOL, "fan=quiet sleep=on mode=off", "fan sleep", "fan sleep"},
  };
  // The recorded heat status with the mode byte of another state (byte 7: power 0x10, display 0x20 as recorded;
  // status modes 1 cool, 2 fan, 4 heat), its check byte made again.
  const struct { const char *name; uint8_t byte; } STATES[] = {
      {"tcl cool", 0x11}, {"tcl fan", 0x12}, {"tcl heat", 0x14}, {"tcl off", 0x00}};
  int runs = 0, broken = 0;
  for (const PairCase &pc : CASES) {
    const auto &st = STATES[pc.state];
    std::vector<uint8_t> status = hx(HEAT24);
    status[7] = st.byte;
    status.back() = tclXor(status.data(), status.size() - 1);
    TclSettings have;
    float room, outdoor;
    expect(tclParseStatus(status.data(), status.size(), have, room, outdoor), "pairs: status");
    uint8_t present[TCL_SET_LEN];
    runs++;
    broken += pairCheck(st.name, pc, false, [&](const PairSeq &s) {
      AcProtocol &p = tclProtocol();
      PairOutcome o;
      String err;
      p.applyExtra("beeper", "off", err);
      p.end();
      fromAc.clear();
      p.setListenOnly(false);
      p.begin();
      run();
      fromAc = status;
      run();
      sent.clear();
      pairGive(o, s, giveItem);
      if (!o.accepted) return o;
      run();
      // No set frame: the unit keeps what it has, with the beeper as chosen.
      TclSettings unchanged = have;
      for (const PairItem &c : s)
        if (c.key == "beeper") unchanged.beeper = c.value == "on";
      tclBuildSet(unchanged, present);
      const uint8_t *f = sent.size() == TCL_SET_LEN ? sent.data() : present;
      for (const PairItem &c : s) o.carried.push_back(holds(f, c));
      o.failed = p.failedKeys();
      o.replaced = p.replacedKeys();
      return o;
    });
  }
  printf("tcl sequences: %d run, %d rules broken\n", runs, broken);
  expect(broken == 0 && runs <= 40, "sequences: every loss is named, within the test budget");
  tclProtocol().end();
}

// A status frame of payload length len, all zero but the given bytes (frame index, value).
static std::vector<uint8_t> codeFrame(uint8_t len, const std::vector<std::pair<int, int>> &set) {
  std::vector<uint8_t> f(len + 6, 0);
  f[0] = 0xBB;
  f[1] = 0x01;
  f[3] = 0x04;
  f[4] = len;
  for (const auto &b : set) f[b.first] = (uint8_t)b.second;
  f.back() = tclXor(f.data(), f.size() - 1);
  return f;
}

// The code numbers of a frame, ascending, as "1,42"; "?" if it is no status frame.
static std::string codesOf(const std::vector<uint8_t> &f) {
  TclSettings s;
  float room, outdoor;
  uint8_t bits[11];
  memset(bits, 0xA5, sizeof(bits));
  if (!tclParseStatus(f.data(), f.size(), s, room, outdoor, bits)) return "?";
  std::string out;
  for (int n = 0; n < 88; n++)
    if (bits[n / 8] >> (n % 8) & 1) out += (out.empty() ? "" : ",") + std::to_string(n);
  return out;
}

static void testUnitCodes() {
  // The error table: the code of bits 0..7 of each byte, 0 = none.
  static const struct { int at, code[8]; } TABLE[] = {
      {16, {56, 57, 0, 1, 54, 55, 52, 53}},   {41, {1, 2, 3, 4, 5, 6, 7, 8}},
      {42, {9, 10, 11, 12, 13, 14, 15, 16}},  {43, {17, 18, 19, 20, 21, 22, 23, 24}},
      {44, {0, 0, 0, 0, 25, 0, 26, 78}},      {56, {27, 28, 29, 30, 31, 32, 33, 0}},
      {57, {34, 35, 36, 37, 38, 39, 40, 0}},  {58, {41, 42, 43, 44, 45, 46, 47, 0}},
      {59, {48, 49, 50, 51, 64, 0, 0, 0}},    {65, {0, 0, 0, 0, 0, 0, 80, 0}},
      {66, {0, 0, 0, 0, 0, 0, 79, 0}}};
  for (const auto &t : TABLE)
    for (int bit = 0; bit < 8; bit++) {
      const std::string want = t.code[bit] ? std::to_string(t.code[bit]) : "";
      expect(codesOf(codeFrame(0x3E, {{t.at, 1 << bit}})) == want, "codes: every bit of the table");
    }
  expect(codesOf(codeFrame(0x3E, {})) == "", "codes: none");
  for (int at = 56; at <= 59; at++)
    expect(codesOf(codeFrame(0x3E, {{at, 0x81}})) == "", "codes: bit 7 suppresses the byte");
  expect(codesOf(codeFrame(0x3E, {{16, 0x80}, {44, 0x80}})) == "53,78", "codes: bit 7 of the other bytes is a code");
  // A byte at or past the checksum is not read: whatever lies behind a short frame in the receive buffer is left alone.
  for (uint8_t len : {0x37, 0x3B}) {
    std::vector<uint8_t> f = codeFrame(len, {{59, 0x01}});
    const size_t n = f.size();
    f.resize(TCL_FRAME_MAX, 0x7F);
    TclSettings s;
    float room, outdoor;
    uint8_t bits[11];
    expect(tclParseStatus(f.data(), n, s, room, outdoor, bits) && bits[6] == 0x01 && !bits[9] && !bits[10],
           "codes: the short lengths end before bytes 65 and 66");
  }
  expect(codesOf(codeFrame(0x3E, {{65, 0x40}, {66, 0x40}})) == "79,80", "codes: LEN 0x3E has bytes 65 and 66");
  expect(codesOf(codeFrame(0x3E, {{16, 0x08}, {41, 0x01}})) == "1", "codes: code 1 once");
  expect(codesOf(codeFrame(0x37, {{59, 0x02}, {58, 0x02}})) == "42,49", "codes: several, ascending");

  AcProtocol &p = tclProtocol();
  UnitCodes u{};
  p.end();
  fromAc.clear();
  p.setListenOnly(false);
  p.begin();
  expect(p.unitCodes(u) && !u.known, "codes: not known before a status");
  restart(HEAT24);
  expect(p.unitCodes(u) && u.known && p.state().error == 0 && !p.state().errorKnown,
         "codes: known with a status, no error code");
  for (uint8_t b : codeFrame(0x37, {{58, 0x02}})) fromAc.push_back(b);
  run();
  expect(p.unitCodes(u) && u.known && u.bits[5] == 0x04, "codes: of the latest status");
  after(60000);
  expect(!p.linkUp() && p.unitCodes(u) && !u.known, "codes: unknown with the link lost");
  restart(HEAT24);
  p.end();
  expect(p.unitCodes(u) && !u.known, "codes: unknown after end()");
  restart(HEAT24);
  p.begin();
  expect(p.unitCodes(u) && !u.known, "codes: unknown after begin()");
  restart(HEAT24);
  tplDumpModule(p);
  p.end();
}

int main() {
  testDropped();
  testFrames();
  testSet();
  testLink();
  testReceiveOnly();
  testMoreSettings();
  testCommandKeys();
  testStream();
  testPairs();
  testUnitCodes();
  printf("tcl: %d checks, %d failures\n", checks, fails);
  return fails ? 1 : 0;
}
