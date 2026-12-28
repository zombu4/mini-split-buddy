// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of src/acaux.cpp and src/proto/proto_aux.cpp against frames captured from a Della (AUX protocol) unit (2026-12-26) and the
// AUX_HVAC_Protocol README examples (auxproto.md lines 200-231, 1125-1142; see reference/AUX_SPEC.md).
// Build and run: sh test/native/run.sh
#include "acaux.h"
#include "acuart.h"
#include "bridge.h"
#include "config.h"
#include "proto/proto_aux.h"
#include <vector>

uint32_t fake_ms = 1000;
EspStub ESP;
Config cfg;

// ---- UART / bridge stubs: a byte queue from the "AC" and a capture of what the engine sends.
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
static bool sentIs(const char *h) { bool ok = sent == hx(h); if (!ok) { printf("  sent:"); for (auto b : sent) printf(" %02X", b); printf("\n  want: %s\n", h); } sent.clear(); return ok; }
static void feed(const char *h) { auto v = hx(h); fromAc.insert(fromAc.end(), v.begin(), v.end()); }
static void run(int n = 3) { for (int i = 0; i < n; i++) { auxLoop(); fake_ms += 1; } }

// A frame given without its CRC, completed with auxCrc.
static std::vector<uint8_t> withCrc(const char *h) {
  auto v = hx(h);
  uint16_t c = auxCrc(v.data(), v.size());
  v.push_back(c >> 8);
  v.push_back(c & 0xFF);
  return v;
}
static void feedCrc(const char *h) { auto v = withCrc(h); fromAc.insert(fromAc.end(), v.begin(), v.end()); }
static void runModule(int n = 3) { for (int i = 0; i < n; i++) { auxProtocol().loop(); fake_ms += 1; } }

// Small status captured from the Della unit on 2026-12-26 (body 01 11 7F 12 8C 20 00 22 00 00 20 00 10 00 05):
// power on, cool, 23.5 C, fan high, horizontal swing, display on.
static const char *CAPTURED_ON = "BB 00 07 00 00 00 0F 00 01 11 7F 12 8C 20 00 22 00 00 20 00 10 00 05";
// The same body with the power bit (body byte 10, 0x20) cleared.
static const char *CAPTURED_OFF = "BB 00 07 00 00 00 0F 00 01 11 7F 12 8C 20 00 22 00 00 00 00 10 00 05";

// Restart the module and let it decode one status, so that queued commands are judged against it.
static void restartWith(const char *status) {
  auxProtocol().end();
  auxProtocol().begin();
  feedCrc(status); runModule();
  sent.clear();
}
// Ping, answer the small request with status, and compare the set frame built from the queued commands.
static void expectSet(const char *status, const char *frame, const char *what) {
  feed("BB 00 01 00 00 00 00 00 43 FF"); runModule();
  sent.clear();
  feedCrc(status); runModule();
  expect(sent == withCrc(frame), what);
  sent.clear();
}

// The scheduler's start: the clean bit, with the unit off only, checked again when the set frame is built.
static void testSelfClean() {
  AcProtocol &p = auxProtocol();
  String err;
  expect(p.caps() & CAP_SELF_CLEAN, "self clean capability");
  restartWith(CAPTURED_OFF);
  expect(!p.startSelfClean(err), "refused without a ping");
  feed("BB 00 01 00 00 00 00 00 43 FF"); runModule();
  sent.clear();
  expect(p.startSelfClean(err), "queued while off");
  expect(p.selfCleanOutcome() == CSEND_PENDING, "pending until the set frame is on the wire");
  expectSet(CAPTURED_OFF, "BB 00 06 80 00 00 0F 00 01 01 7F 12 8C 20 00 22 00 00 04 00 10 00 05", "self clean set frame");
  expect(p.selfCleanOutcome() == CSEND_SENT, "sent");

  restartWith(CAPTURED_ON);
  feed("BB 00 01 00 00 00 00 00 43 FF"); runModule();
  expect(!p.startSelfClean(err), "refused while on");

  restartWith(CAPTURED_OFF);
  feed("BB 00 01 00 00 00 00 00 43 FF"); runModule();
  expect(p.startSelfClean(err), "queued while off, switched on before the set frame");
  expectSet(CAPTURED_ON, "BB 00 06 80 00 00 0F 00 01 01 7F 12 8C 20 00 22 00 00 20 00 10 00 05",
            "no clean bit for a running unit");
  expect(p.selfCleanOutcome() == CSEND_RUNNING, "dropped: unit running");

  // Clean, then power on, in one set frame: power without the clean bit (AUX_SPEC.md 4.4).
  ClimateCommand on;
  on.power = 1;
  restartWith(CAPTURED_OFF);
  feed("BB 00 01 00 00 00 00 00 43 FF"); runModule();
  expect(p.startSelfClean(err) && p.apply(on, err), "queue clean, power on");
  expect(!auxPendingState().clean && auxPendingState().power, "pending state without the clean bit");
  expectSet(CAPTURED_OFF, "BB 00 06 80 00 00 0F 00 01 01 7F 12 8C 20 00 22 00 00 20 00 10 00 05", "clean then on");
  expect(p.selfCleanOutcome() == CSEND_REPLACED, "dropped by the power on: replaced, not running");

  // A unit that is cleaning (off, clean bit in its status) is switched on: the bit is not copied.
  static const char *CLEANING = "BB 00 07 00 00 00 0F 00 01 11 7F 12 8C 20 00 22 00 00 04 00 10 00 05";
  ClimateCommand cool;
  cool.mode = CL_COOL;
  restartWith(CLEANING);
  expect(p.apply(cool, err), "mode while cleaning");
  expectSet(CLEANING, "BB 00 06 80 00 00 0F 00 01 01 7F 12 8C 20 00 22 00 00 20 00 10 00 05", "no clean bit with on");

  // A TCP bridge client arrives before the frame is out: the clean is dropped and is not sent afterwards.
  restartWith(CAPTURED_OFF);
  feed("BB 00 01 00 00 00 00 00 43 FF"); runModule();
  expect(p.applyExtra("vertical_louver", "3", err) && p.startSelfClean(err), "queue louver, clean");
  p.setPaused(true);
  expect(p.selfCleanOutcome() == CSEND_SILENCED, "dropped by the pause");
  p.setPaused(false);
  expect(auxPendingState().vlouver == auxState().vlouver, "the queued louver is dropped too");

  restartWith(CAPTURED_OFF);
  feed("BB 00 01 00 00 00 00 00 43 FF"); runModule();
  expect(p.startSelfClean(err), "queue clean");
  p.setListenOnly(true);
  expect(p.selfCleanOutcome() == CSEND_SILENCED && !auxPendingState().clean, "dropped by listen only");
  p.setListenOnly(false);

  // The unit does not answer the status request before the set frame.
  restartWith(CAPTURED_OFF);
  feed("BB 00 01 00 00 00 00 00 43 FF"); runModule();
  expect(p.startSelfClean(err), "queue clean");
  runModule();
  fake_ms += cfg.reply_timeout_ms;
  runModule();
  expect(p.selfCleanOutcome() == CSEND_NO_REPLY, "dropped: no reply");
  p.end();
}

// A set temperature has no effect in fan mode, so it is refused, also when the same command selects fan mode.
static void testFanModeSetpoint() {
  String err;
  restartWith(CAPTURED_ON);  // cool
  AcCommand fanAndTemp; fanAndTemp.mode = MODE_FAN; fanAndTemp.setpoint = 22.0f;
  expect(!auxQueueCommand(fanAndTemp, err) && !strcmp(err.c_str(), "no set temperature in fan mode"),
         "fan mode with a temperature refused");
  AcCommand fan; fan.mode = MODE_FAN;
  expect(auxQueueCommand(fan, err), "fan mode queued");
  AcCommand temp; temp.setpoint = 22.0f;
  expect(!auxQueueCommand(temp, err), "temperature after a queued fan mode refused");
  AcCommand coolAndTemp; coolAndTemp.mode = MODE_COOL; coolAndTemp.setpoint = 22.0f;
  expect(auxQueueCommand(coolAndTemp, err), "leaving fan mode with a temperature accepted");
}

// Commands queued before one set frame take effect in order.
static void testNewestWins() {
  AcProtocol &p = auxProtocol();
  String err;

  ClimateCommand off, cool;
  off.mode = CL_OFF;
  cool.mode = CL_COOL;
  restartWith(CAPTURED_OFF);
  expect(p.apply(off, err) && p.apply(cool, err), "queue off, cool");
  expectSet(CAPTURED_OFF, "BB 00 06 80 00 00 0F 00 01 01 7F 12 8C 20 00 22 00 00 20 00 10 00 05", "off then cool: on");

  ClimateCommand turbo, low, quiet;
  turbo.fan = CF_TURBO;
  low.fan = CF_LOW;
  quiet.fan = CF_QUIET;
  restartWith(CAPTURED_ON);
  expect(p.apply(turbo, err) && p.apply(low, err), "queue turbo, low");
  expectSet(CAPTURED_ON, "BB 00 06 80 00 00 0F 00 01 01 7F 12 8C 60 00 22 00 00 20 00 10 00 05", "turbo then low: low");

  restartWith(CAPTURED_ON);
  expect(p.apply(quiet, err) && p.apply(turbo, err), "queue quiet, turbo");
  expectSet(CAPTURED_ON, "BB 00 06 80 00 00 0F 00 01 01 7F 12 8C 20 40 22 00 00 20 00 10 00 05", "quiet then turbo");

  restartWith(CAPTURED_ON);
  expect(p.applyExtra("mute", "1", err) && p.applyExtra("turbo", "1", err), "queue mute, turbo extras");
  expectSet(CAPTURED_ON, "BB 00 06 80 00 00 0F 00 01 01 7F 12 8C 20 40 22 00 00 20 00 10 00 05", "mute then turbo");

  restartWith(CAPTURED_ON);
  expect(p.applyExtra("health", "1", err) && p.applyExtra("sleep", "1", err), "queue health, sleep extras");
  expectSet(CAPTURED_ON, "BB 00 06 80 00 00 0F 00 01 01 7F 12 8C 20 00 26 00 00 20 00 10 00 05", "health then sleep");

  restartWith(CAPTURED_OFF);
  expect(p.applyExtra("mildew", "1", err) && p.applyExtra("clean", "1", err), "queue mildew, clean extras");
  expectSet(CAPTURED_OFF, "BB 00 06 80 00 00 0F 00 01 01 7F 12 8C 20 00 22 00 00 04 00 10 00 05", "mildew then clean");

  restartWith(CAPTURED_ON);
  expect(p.applyExtra("health", "1", err) && p.apply(turbo, err), "queue health, turbo");
  expectSet(CAPTURED_ON, "BB 00 06 80 00 00 0F 00 01 01 7F 12 8C 20 40 22 00 00 22 00 10 00 05", "health and turbo");

  ClimateCommand dry, fanOnly;
  dry.mode = CL_DRY;
  fanOnly.mode = CL_FAN;
  restartWith(CAPTURED_ON);
  expect(p.apply(turbo, err) && p.apply(dry, err), "queue turbo, dry");
  expectSet(CAPTURED_ON, "BB 00 06 80 00 00 0F 00 01 01 7F 12 8C 20 00 42 00 00 20 00 10 00 05", "turbo then dry");

  restartWith(CAPTURED_ON);
  expect(p.applyExtra("sleep", "1", err) && p.apply(fanOnly, err), "queue sleep, fan only");
  expectSet(CAPTURED_ON, "BB 00 06 80 00 00 0F 00 01 01 7F 12 8C 20 00 C2 00 00 20 00 10 00 05", "sleep then fan");

  restartWith(CAPTURED_ON);
  expect(!p.applyExtra("clean", "1", err), "clean refused while on");
  expect(p.apply(off, err) && p.applyExtra("clean", "1", err), "off then clean accepted");
  expectSet(CAPTURED_ON, "BB 00 06 80 00 00 0F 00 01 01 7F 12 8C 20 00 22 00 00 04 00 10 00 05", "off then clean");

  restartWith(CAPTURED_ON);
  expect(p.apply(off, err), "queue off");
  expectSet(CAPTURED_ON, "BB 00 06 80 00 00 0F 00 01 01 7F 12 8C 20 00 22 00 00 00 00 10 00 05", "off");
  expect(p.applyExtra("clean", "1", err), "clean accepted while the sent off is unconfirmed");

  ClimateCommand swingOff;
  swingOff.swing = CS_OFF;
  restartWith(CAPTURED_ON);
  expect(p.applyExtra("vertical_louver", "3", err) && p.apply(swingOff, err), "queue louver 3, swing off");
  expectSet(CAPTURED_ON, "BB 00 06 80 00 00 0F 00 01 01 7B F2 8C 20 00 22 00 00 20 00 10 00 05", "louver kept");

  restartWith(CAPTURED_ON);
  bool accepted = true;
  for (int i = 0; i < 16; i++) accepted = accepted && p.apply(cool, err);
  expect(accepted && !p.apply(cool, err), "seventeenth queued command refused");
  expect(!strcmp(err.c_str(), "command queue full"), "the refusal says why");

  // Health queued while the unit was on; the status read before the set frame says off: health is left out.
  restartWith(CAPTURED_ON);
  expect(p.applyExtra("health", "1", err), "health accepted while on");
  expectSet(CAPTURED_OFF, "BB 00 06 80 00 00 0F 00 01 01 7F 12 8C 20 00 22 00 00 00 00 10 00 05", "no health while off");
  p.end();
}

// Power on without a mode, and the unit's Fahrenheit display bit (body byte 7 bit 0x02, set in the captured body).
static void testPowerAndUnit() {
  AcProtocol &p = auxProtocol();
  String err;
  expect(p.powerDirect(), "power on needs no mode");
  restartWith(CAPTURED_OFF);
  ClimateCommand on;
  on.power = 1;
  expect(p.apply(on, err), "queue power on");
  expectSet(CAPTURED_OFF, "BB 00 06 80 00 00 0F 00 01 01 7F 12 8C 20 00 22 00 00 20 00 10 00 05",
            "set frame for power on: power bit, mode as it was");

  restartWith(CAPTURED_ON);
  AcCommand celsius;
  celsius.fahrenheit = 0;
  expect(auxQueueCommand(celsius, err), "queue fahrenheit off");
  expectSet(CAPTURED_ON, "BB 00 06 80 00 00 0F 00 01 01 7F 12 8C 20 00 20 00 00 20 00 10 00 05",
            "set frame for fahrenheit off");
  p.end();
}

static void testModule() {
  AcProtocol &p = auxProtocol();
  expect(p.id() == PROTO_AUX, "module id");
  LineSettings l = p.line();
  expect(l.baud == 4800 && l.data_bits == 8 && l.parity == 'E' && l.stop_bits == 1, "line 4800 8E1");

  uint8_t probe[16];
  size_t n = p.probe(probe, sizeof(probe));
  expect(std::vector<uint8_t>(probe, probe + n) == hx("BB 00 06 80 00 00 02 00 11 01 2B 7E"), "probe bytes");
  expect(p.probe(probe, 11) == 0, "probe refuses a short buffer");

  p.begin();
  sent.clear();
  expect(!p.frameSeen() && !p.state().valid && !p.linkUp(), "nothing seen after begin");
  String x;
  p.extrasJson(x);
  expect(x.s == "{}", "no extras before the first status");

  uint32_t traffic = p.trafficCount();
  feed("BB 00 01 00 00 00 00 00 43 FE"); runModule();
  expect(!p.frameSeen(), "a frame with a bad CRC is not seen");

  // aux_maps_cool_high
  feedCrc(CAPTURED_ON); runModule();
  const ClimateState &s = p.state();
  expect(p.frameSeen(), "frame seen");
  expect(p.trafficCount() > traffic, "traffic counted");
  expect(s.valid && s.mode == CL_COOL, "aux_maps_cool_high: mode");
  expect(s.target == 23.5f, "aux_maps_cool_high: target");
  expect(s.fan == CF_HIGH, "aux_maps_cool_high: fan");
  expect(s.swing == CS_HORIZONTAL, "horizontal swing");
  expect(isnan(s.room) && isnan(s.outdoor) && s.error == 0, "no big status yet");

  feed("BB 00 07 00 00 00 19 00 01 21 E0 39 00 02 54 36 36 36 36 64 28 28 2B 39 00 00 AB 2D 00 00 00 03 00 84 3F");
  runModule();
  expect(fabsf(p.state().room - 22.3f) < 0.01f && fabsf(p.state().outdoor - 8.0f) < 0.01f, "room and outdoor");

  p.extrasJson(x);
  expect(x.s == "{\"turbo\":false,\"mute\":false,\"sleep\":false,\"health\":false,\"clean\":false,"
                "\"display\":true,\"mildew\":false,\"fahrenheit\":true,\"power_limit\":false,\"power_limit_value\":0,"
                "\"vertical_louver\":7}",
         "extras JSON");

  // Descriptions: what they offer is what applyExtra() takes. The big status above is that of an inverter unit.
  ExtraInfo info;
  for (const char *k : {"turbo", "mute", "sleep", "health", "clean", "display", "mildew", "fahrenheit", "power_limit"})
    expect(p.extraInfo(k, info) && info.kind == EX_BOOL && info.available, k);
  expect(p.extraInfo("power_limit_value", info) && info.kind == EX_NUMBER && info.min == 30 && info.max == 100 &&
             info.step == 1 && !strcmp(info.unit, "%") && info.available,
         "power limit value described");
  expect(p.extraInfo("vertical_louver", info) && info.kind == EX_CHOICE && info.available, "louver described");
  size_t options = 0;
  for (; info.options[options]; options++) expect(info.labels[options] != nullptr, "a label for each option");
  expect(options == 7 && !info.labels[options], "seven louver positions");
  expect(!p.extraInfo("nosuch", info), "unknown key not described");

  // aux_off_maps_cl_off
  feedCrc(CAPTURED_OFF); runModule();
  expect(p.state().valid && p.state().mode == CL_OFF, "aux_off_maps_cl_off");
  feedCrc(CAPTURED_ON); runModule();

  // neutral command -> set frame (AUX_SPEC.md 4.3)
  String err;
  float lo = 0, hi = 0;
  p.targetRange(CL_COOL, lo, hi);
  expect(lo == 16.0f && hi == 32.0f, "target range");
  ClimateCommand bad;
  bad.target = 40.0f;
  expect(!p.apply(bad, err), "setpoint out of range refused");
  ClimateCommand badMode;
  badMode.mode = CL_FAN + 1;
  expect(!p.apply(badMode, err), "unknown mode refused");
  ClimateCommand c;
  c.mode = CL_HEAT;
  c.target = 20.0f;
  c.fan = CF_LOW;
  c.swing = CS_VERTICAL;
  expect(p.apply(c, err), "apply");
  sent.clear();
  feed("BB 00 01 00 00 00 00 00 43 FF"); runModule();
  expect(sentIs("BB 00 01 80 01 00 08 00 1C 27 00 00 00 00 00 00 1E 58 BB 00 06 80 00 00 02 00 11 01 2B 7E"),
         "ping reply and small request");
  expect(p.linkUp(), "link up after a ping");
  feedCrc(CAPTURED_ON); runModule();
  expect(sent == withCrc("BB 00 06 80 00 00 0F 00 01 01 60 F2 0C 60 00 82 00 00 20 00 10 00 00"),
         "set frame for heat, 20 C, fan low, vertical swing");
  sent.clear();

  // extras by key and value
  expect(p.applyExtra("turbo", "on", err), "turbo on");
  expect(p.applyExtra("vertical_louver", "3", err), "vertical_louver 3");
  expect(!p.applyExtra("vertical_louver", "6", err), "vertical_louver 6 refused");
  expect(!p.applyExtra("vertical_louver", "-1", err), "vertical_louver -1 refused");
  expect(!p.applyExtra("sleep", "maybe", err), "bad boolean refused");
  expect(!p.applyExtra("nosuch", "1", err), "unknown key refused");
  expect(!p.applyExtra("vlouver", "3", err) && !p.applyExtra("powlim", "on", err), "no abbreviated extras");
  expect(p.applyExtra("fahrenheit", "off", err), "fahrenheit off");
  ExtraInfo louver;
  p.extraInfo("vertical_louver", louver);
  for (size_t i = 0; louver.options[i]; i++)
    expect(p.applyExtra("vertical_louver", louver.options[i], err), "every louver option accepted");

  // Power limit: the big status above is that of an inverter unit; 30..100 percent, whole numbers.
  expect(p.applyExtra("power_limit", "on", err), "power_limit on");
  expect(p.applyExtra("power_limit_value", "30", err), "power limit 30 %");
  expect(p.applyExtra("power_limit_value", "100", err), "power limit 100 %");
  for (const char *bad : {"29", "101", "", "50x", "50.5"})
    expect(!p.applyExtra("power_limit_value", bad, err) && !strcmp(err.c_str(), "bad power_limit_value (30..100)"),
           "power limit value refused");
  expect(auxPendingState().powlim_on && auxPendingState().powlim_val == 100, "queued power limit");
  restartWith(CAPTURED_ON);  // no big status: not known to be an inverter unit
  feed("BB 00 01 00 00 00 00 00 43 FF"); runModule();
  expect(!p.applyExtra("power_limit_value", "50", err) && !strcmp(err.c_str(), "power limit only on inverter units"),
         "power limit value on inverter units only");

  // listen only: a ping is parsed and nothing is sent
  p.end();
  p.begin();
  p.setListenOnly(true);
  sent.clear();
  feed("BB 00 01 00 00 00 00 00 43 FF"); runModule();
  expect(p.frameSeen() && sent.empty(), "listen only sends nothing");
  p.setListenOnly(false);
  p.end();
}

// What waits when sending stops is dropped, a receive-only wiring refuses, and a lost link stays lost.
static void testSendRules() {
  AcProtocol &p = auxProtocol();
  String err;
  const uint8_t raw[2] = {0x21, 0x01};
  ClimateCommand cool;
  cool.mode = CL_COOL;

  // A command and a raw frame queued before a TCP bridge client arrives are not sent after it left.
  restartWith(CAPTURED_OFF);
  expect(p.apply(cool, err) && auxSendRaw(raw, 2, 0x06), "queued before the pause");
  p.setPaused(true);
  expect(!auxSendRaw(raw, 2, 0x06), "raw frame refused while paused");
  p.setPaused(false);
  expect(!auxPendingState().power, "queued command dropped by the pause");
  feed("BB 00 01 00 00 00 00 00 43 FF"); runModule();
  expect(sent.size() == 18, "only the ping reply after the pause");

  // Receive-only wiring.
  restartWith(CAPTURED_OFF);
  canSend = false;
  expect(!p.apply(cool, err) && !strcmp(err.c_str(), "no TX pin"), "command refused without TX");
  err = "";
  expect(!p.startSelfClean(err), "self clean refused without TX");
  expect(!auxSendRaw(raw, 2, 0x06), "raw frame refused without TX");
  feed("BB 00 01 00 00 00 00 00 43 FF"); runModule(5);
  expect(sent.empty(), "nothing written without TX");
  canSend = true;

  // The link expires for good: half a millis() range and more later it is still down.
  restartWith(CAPTURED_ON);
  feed("BB 00 01 00 00 00 00 00 43 FF"); runModule();
  expect(p.linkUp(), "link up after a ping");
  fake_ms += 10000;
  runModule();
  expect(!p.linkUp(), "link down after 10 s");
  fake_ms += 0xFFFFFFFFu - 5000u;  // millis() is about 5 s past the last ping again
  expect(!p.linkUp(), "no link from a wrapped ping time");
  sent.clear();
  p.end();

  // A command that waits when the link expires is dropped, counted and logged.
  restartWith(CAPTURED_OFF);
  feed("BB 00 01 00 00 00 00 00 43 FF"); runModule();
  expect(p.apply(cool, err), "queued with the link up");
  const uint32_t failed = auxStats().cmd_failed;
  auxLogClear();
  fake_ms += 10000;
  runModule();
  expect(auxStats().cmd_failed == failed + 1, "dropped command counted");
  expect(auxLogCount() > 0 && auxLogAt(0).dir == 'E', "dropped command logged");
  expect(!auxPendingState().power, "and it is gone");
  sent.clear();
  p.end();
}

int main() {
  // config defaults that the engine reads (values from src/config.cpp configDefaults)
  memset(&cfg, 0, sizeof(cfg));
  cfg.aux_enabled = 1; cfg.ping_reply = 1; cfg.poll_ms = 7000; cfg.reply_timeout_ms = 580;
  cfg.packet_timeout_ms = 150; cfg.hlouver_off_value = 0xE0;

  // 1. CRC on captured frames and README examples
  struct { const char *f; uint16_t c; } crcs[] = {
      {"BB 00 01 00 00 00 00 00", 0x43FF},
      {"BB 00 07 00 00 00 19 00 01 20 E4 39 00 02 55 36 36 36 36 64 28 28 2C 39 00 00 AB 2D 00 00 00 03 00", 0x7E40},
      {"BB 00 07 00 00 00 19 00 01 21 E0 39 00 02 54 36 36 36 36 64 28 28 2B 39 00 00 AB 2D 00 00 00 03 00", 0x843F},
      {"BB 00 01 80 01 00 08 00 1C 27 00 00 00 00 00 00", 0x1E58},
      {"BB 00 06 80 00 00 0F 00 01 01 97 00 02 60 00 20 00 00 00 00 00 00 00", 0x94FD},
      {"BB 00 07 00 00 00 04 00 01 01 94 FD", 0xA400},
  };
  for (auto &t : crcs) { auto v = hx(t.f); expect(auxCrc(v.data(), v.size()) == t.c, t.f); }

  auxBegin();
  // 2. nothing is sent before the first ping
  fake_ms += 8000; run();
  expect(sent.empty(), "silent before first ping");

  // 3. AC ping -> exact ping reply, then the poll's small-status request
  feed("BB 00 01 00 00 00 00 00 43 FF"); run(1);
  expect(sentIs("BB 00 01 80 01 00 08 00 1C 27 00 00 00 00 00 00 1E 58"), "ping reply");
  run(1);
  expect(sentIs("BB 00 06 80 00 00 02 00 11 01 2B 7E"), "small status request");

  // 4. small status reply (README example body with CMD 0x11) -> big request
  {
    auto body = hx("BB 00 07 00 00 00 0F 00 01 11 97 00 02 60 00 20 00 00 00 00 00 00 00");
    uint16_t c = auxCrc(body.data(), body.size());
    body.push_back(c >> 8); body.push_back(c & 0xFF);
    fromAc.insert(fromAc.end(), body.begin(), body.end());
  }
  run(2);
  expect(sentIs("BB 00 06 80 00 00 02 00 21 01 1B 7E"), "big status request after small reply");
  const AcState &s = auxState();
  expect(s.small_valid, "small decoded");
  expect(fabsf(s.setpoint - 26.0f) < 0.01f, "setpoint 0x97>>3=18 -> 26.0");
  expect(s.vlouver == 7, "vlouver 0x97&7 = 7");
  expect(s.fan == FAN_LOW, "fan 0x60 = low");
  expect(s.mode == MODE_COOL, "mode 0x20 = cool");
  expect(!s.power, "power bit clear");

  // 5. captured big status -> decode per AUX_SPEC.md 7.1
  feed("BB 00 07 00 00 00 19 00 01 21 E0 39 00 02 54 36 36 36 36 64 28 28 2B 39 00 00 AB 2D 00 00 00 03 00 84 3F");
  run(2);
  expect(s.big_valid, "big decoded");
  expect(fabsf(s.ambient - 22.3f) < 0.01f, "ambient 22.3");
  expect(s.t_inbound == 22 && s.t_outdoor == 8 && s.t_outbound == 8 && s.t_compressor == 11, "temperatures 22/8/8/11");
  expect(s.inverter && s.inverter_power == 0 && s.real_fan == 2 && !s.defrost, "inverter, 0 %, fan 2, no defrost");
  expect(auxStats().poll_ok == 1, "poll sequence completed");

  // 6. command with no changes reproduces the README set-params frame (CRC 94 FD); ack accepted
  AcCommand none; String err;
  expect(auxQueueCommand(none, err), "queue command");
  run(1);
  expect(sentIs("BB 00 06 80 00 00 02 00 11 01 2B 7E"), "command step 1: small request");
  {
    auto body = hx("BB 00 07 00 00 00 0F 00 01 11 97 00 02 60 00 20 00 00 00 00 00 00 00");
    uint16_t c = auxCrc(body.data(), body.size());
    body.push_back(c >> 8); body.push_back(c & 0xFF);
    fromAc.insert(fromAc.end(), body.begin(), body.end());
  }
  run(2);
  expect(sentIs("BB 00 06 80 00 00 0F 00 01 01 97 00 02 60 00 20 00 00 00 00 00 00 00 94 FD"), "set frame = README example");
  feed("BB 00 07 00 00 00 04 00 01 01 94 FD A4 00");
  run(2);
  expect(sentIs("BB 00 06 80 00 00 02 00 11 01 2B 7E"), "command step 3: small request after ack");

  // 7. setpoint 24.5 + power on + fan high: encoding per AUX_SPEC.md 4.3
  {
    auto body = hx("BB 00 07 00 00 00 0F 00 01 11 97 00 02 60 00 20 00 00 00 00 00 00 00");
    uint16_t c = auxCrc(body.data(), body.size());
    body.push_back(c >> 8); body.push_back(c & 0xFF);
    fromAc.insert(fromAc.end(), body.begin(), body.end());
    run(2);
    expect(auxStats().cmd_ok == 1, "first command completed");
    AcCommand cmd; cmd.setpoint = 24.5f; cmd.power = 1; cmd.fan = FAN_HIGH;
    expect(auxQueueCommand(cmd, err), "queue command 2");
    run(1); sent.clear();
    fromAc.insert(fromAc.end(), body.begin(), body.end());
    run(2);
    // byte10: (0x97&7)|((24-8)<<3)=0x87; byte12: 0x02|0x80=0x82; byte13: 0x20 (high); byte18: 0x20 (power); byte22: 5
    auto want = hx("BB 00 06 80 00 00 0F 00 01 01 87 00 82 20 00 20 00 00 20 00 00 00 05");
    uint16_t wc = auxCrc(want.data(), want.size());
    want.push_back(wc >> 8); want.push_back(wc & 0xFF);
    expect(sent == want, "set frame for 24.5 C, power on, fan high");
    sent.clear();
  }

  // 8. a frame with a bad CRC is counted and ignored
  uint32_t crcBefore = auxStats().rx_crc_errors;
  feed("BB 00 01 00 00 00 00 00 43 FE"); run(2);
  expect(auxStats().rx_crc_errors == crcBefore + 1, "bad CRC counted");

  // 9. the engine behind the AcProtocol interface
  testModule();
  testNewestWins();
  testPowerAndUnit();
  testFanModeSetpoint();
  testSelfClean();
  testSendRules();

  printf("%d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
