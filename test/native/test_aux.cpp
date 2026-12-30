// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of src/acaux.cpp and src/proto/proto_aux.cpp against frames captured from a Della (AUX protocol) unit (2026-12-26) and the
// AUX_HVAC_Protocol README examples (auxproto.md lines 200-231, 1125-1142; see reference/AUX_SPEC.md).
// Build and run: sh test/native/run.sh
#include "acaux.h"
#include "acuart.h"
#include "bridge.h"
#include "config.h"
#include "proto/proto_aux.h"
#include "pairs.h"
#include "tpl_dump.h"
#include <vector>
// parseCommandField() and parseBool() of src/web.cpp, cut out of it by run.sh: the rest of that file is the web server.
#include "api_core.h"
#include "msb_web_fields.inc"

// The registry creates one module at a time; this file tests one and keeps it.
static AcProtocol &auxProtocol() {
  static AcProtocol *module = auxModule.create();
  return *module;
}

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

// A frame that is not complete packet_timeout_ms after its start byte is given up, also where its rest waits in the
// UART buffer: the rest is junk. A whole frame found by the same pass is read.
static void testSlowPass() {
  const std::vector<uint8_t> f = withCrc(CAPTURED_ON);
  restartWith(CAPTURED_OFF);
  const uint32_t frames = auxStats().rx_frames, timeouts = auxStats().rx_timeouts, junk = auxStats().rx_junk_bytes;
  fromAc.assign(f.begin(), f.begin() + 12);
  runModule();
  fromAc.assign(f.begin() + 12, f.end());
  fake_ms += cfg.packet_timeout_ms;
  runModule();
  expect(auxStats().rx_frames == frames && auxStats().rx_timeouts == timeouts + 1 &&
             auxStats().rx_junk_bytes == junk + f.size() - 12 && !auxState().power,
         "late pass: the part is given up, its rest is junk");
  fromAc.assign(f.begin(), f.begin() + 12);
  runModule();
  fromAc = f;
  fake_ms += cfg.packet_timeout_ms;
  runModule();
  expect(auxStats().rx_frames == frames + 1 && auxStats().rx_timeouts == timeouts + 2 && auxState().power,
         "late pass: the whole frame behind the part is read");
  auxProtocol().end();
}

// midea-props-design.md, Addendum 17 critique B1: busy() from the queued command to the trailing status.
static void testBusy() {
  AcProtocol &p = auxProtocol();
  String err;
  restartWith(CAPTURED_ON);
  feed("BB 00 01 00 00 00 00 00 43 FF"); runModule();
  feedCrc(CAPTURED_ON); runModule();
  expect(!p.busy() && p.failedKeys() == 0, "busy: a status poll is no command");
  ClimateCommand c;
  c.target = 22.0f;
  expect(p.apply(c, err) && p.busy(), "busy: queued");
  runModule();
  feedCrc(CAPTURED_ON); runModule();
  expect(p.busy(), "busy: the set frame is out");
  p.setPaused(true);
  expect(!p.busy() && p.failedKeys() == keyBit(AK_TARGET), "busy: dropped by the pause");
  p.setPaused(false);
  p.end();
}

static const char *PING = "BB 00 01 00 00 00 00 00 43 FF";
// Ping and take the queued commands up to the set frame on the wire; returns that frame.
static std::vector<uint8_t> toSet() {
  feed(PING); runModule();
  sent.clear();
  feedCrc(CAPTURED_ON); runModule();
  std::vector<uint8_t> f = sent;
  sent.clear();
  return f;
}
// The acknowledge of set frame f, with its CRC or with another one.
static void ackSet(const std::vector<uint8_t> &f, bool right) {
  std::vector<uint8_t> a = hx("BB 00 07 00 00 00 04 00 01 01");
  a.push_back(f[23]);
  a.push_back(right ? f[24] : f[24] ^ 1);
  uint16_t c = auxCrc(a.data(), a.size());
  a.push_back(c >> 8);
  a.push_back(c & 0xFF);
  fromAc.insert(fromAc.end(), a.begin(), a.end());
  runModule();
}

// Round 16 review V2 and V8: every place where the engine drops a command names its settings.
static void testFailedKeys() {
  AcProtocol &p = auxProtocol();
  String err;
  cfg.reply_timeout_ms = 500;
  ClimateCommand heat, warm, fanMode, swing;
  heat.mode = CL_HEAT;
  warm.target = 22.0f;
  fanMode.mode = CL_FAN;
  swing.swing = CS_BOTH;
  auto silentFor = [&](uint32_t ms) { fake_ms += ms; runModule(); };

  restartWith(CAPTURED_ON);
  expect(p.apply(heat, err), "failed: queued");
  feed(PING); runModule();  // the small status request goes out
  silentFor(500);
  expect(!p.busy() && p.failedKeys() == keyBit(AK_MODE), "failed: first request unanswered");
  expect(p.apply(heat, err) && p.failedKeys() == 0, "failed: a newer command clears it");
  p.setPaused(true);
  expect(p.failedKeys() == keyBit(AK_MODE), "failed: TCP bridge");
  p.setPaused(false);

  restartWith(CAPTURED_ON);
  expect(p.apply(swing, err) && p.applyExtra("turbo", "on", err), "failed: swing and turbo");
  feed(PING); runModule();
  silentFor(10000);
  expect(p.failedKeys() == (keyBit(AK_SWING) | keyBit(AK_TURBO)), "failed: the pings stop; swing is one setting");

  restartWith(CAPTURED_ON);
  expect(p.apply(warm, err), "failed: set unanswered");
  toSet();
  silentFor(500);
  expect(!p.busy() && p.failedKeys() == keyBit(AK_TARGET), "failed: set frame unanswered");

  restartWith(CAPTURED_ON);
  expect(p.apply(warm, err), "failed: wrong CRC");
  ackSet(toSet(), false);
  expect(p.failedKeys() == keyBit(AK_TARGET), "failed: set frame answered with a wrong CRC");

  restartWith(CAPTURED_ON);
  expect(p.apply(warm, err), "failed: newer value");
  toSet();
  expect(p.apply(warm, err) && p.apply(heat, err), "failed: queued behind the set frame");
  silentFor(500);
  expect(p.failedKeys() == 0 && p.busy(), "failed: a value that waits is not failed");

  restartWith(CAPTURED_ON);
  expect(p.apply(warm, err), "failed: acknowledged");
  ackSet(toSet(), true);
  p.setPaused(true);
  expect(p.failedKeys() == 0, "failed: an acknowledged frame is not failed by what comes after");
  p.setPaused(false);

  restartWith(CAPTURED_ON);
  expect(p.apply(warm, err) && p.apply(fanMode, err), "failed: set point, then fan mode");
  toSet();
  expect(p.failedKeys() == keyBit(AK_TARGET) && p.replacedKeys() == keyBit(AK_TARGET),
         "failed: a set point replaced by fan mode");
  restartWith(CAPTURED_ON);
  AcCommand mode, target;
  mode.mode = MODE_FAN;
  expect(auxQueueCommand(mode, err), "failed: fan mode queued");
  feed(PING); runModule();
  sent.clear();
  target.setpoint = 20;
  expect(!auxQueueCommand(target, err), "failed: a set point in fan mode is refused");
  // A set point taken while the unit was cooling, replayed on a unit that the remote has since set to fan only.
  restartWith(CAPTURED_ON);
  expect(p.apply(warm, err), "failed: set point taken");
  feed(PING); runModule();
  feedCrc("BB 00 07 00 00 00 0F 00 01 11 7F 12 8C 20 00 C2 00 00 20 00 10 00 05"); runModule();
  expect(p.failedKeys() == keyBit(AK_TARGET), "failed: set point left out in fan mode");

  // Round 17 review W2: a fan speed that is a flag on the wire is the setting "fan", from the API and from
  // parseCommandField (/api/cmd and MQTT).
  for (ClFan speed : {CF_TURBO, CF_QUIET}) {
    ClimateCommand flag, low;
    flag.fan = speed;
    low.fan = CF_LOW;
    restartWith(CAPTURED_ON);
    expect(p.apply(flag, err), "failed: fan flag queued");
    toSet();
    silentFor(500);
    expect(p.failedKeys() == keyBit(AK_FAN), "failed: a fan flag is named fan");
    restartWith(CAPTURED_ON);
    expect(p.apply(low, err), "failed: fan low queued");
    toSet();
    silentFor(500);
    expect(p.failedKeys() == keyBit(AK_FAN) && p.apply(flag, err) && p.failedKeys() == 0,
           "failed: a newer fan flag takes the name of the older fan speed");
  }
  // Round 20 review Z1: a waiting "on" of a switch that a later fan command turns off before the frame is made is
  // listed; one that was switched off again, or that only a fan speed had asked for, is not.
  {
    ClimateCommand low, turbo, quiet;
    low.fan = CF_LOW;
    turbo.fan = CF_TURBO;
    quiet.fan = CF_QUIET;
    auto lost = [&](std::initializer_list<const ClimateCommand *> fans, const char *first, const char *value) {
      restartWith(CAPTURED_ON);
      if (first) expect(p.applyExtra(first, "on", err), "replaced: switch");
      if (value) expect(p.applyExtra(first, value, err), "replaced: switch again");
      for (const ClimateCommand *f : fans) expect(p.apply(*f, err), "replaced: fan");
      ackSet(toSet(), true);
      return p.failedKeys();
    };
    expect(lost({&low}, "turbo", nullptr) == keyBit(AK_TURBO), "replaced: turbo on, fan low");
    expect(lost({&low}, "mute", nullptr) == keyBit(AK_MUTE), "replaced: mute on, fan low");
    expect(lost({&quiet}, "turbo", nullptr) == keyBit(AK_TURBO), "replaced: turbo on, fan quiet");
    expect(lost({&turbo}, "mute", nullptr) == keyBit(AK_MUTE), "replaced: mute on, fan turbo");
    expect(lost({&turbo}, "turbo", nullptr) == 0, "replaced: turbo on, fan turbo");
    expect(lost({&low}, "turbo", "off") == 0, "replaced: turbo on, off, fan low");
    expect(lost({&turbo, &low}, nullptr, nullptr) == 0, "replaced: fan turbo, fan low");
    expect(lost({&quiet, &low}, nullptr, nullptr) == 0, "replaced: fan quiet, fan low");
    restartWith(CAPTURED_ON);
    expect(p.apply(low, err) && p.applyExtra("turbo", "on", err), "replaced: fan low, then turbo on");
    ackSet(toSet(), true);
    expect(p.failedKeys() == keyBit(AK_FAN), "replaced: the unit reports turbo, the fan speed is named");
    ClimateCommand dry;
    dry.mode = CL_DRY;
    expect(lost({&dry}, "turbo", nullptr) == keyBit(AK_TURBO), "replaced: turbo on, mode dry");
    restartWith(CAPTURED_ON);
    expect(p.applyExtra("turbo", "on", err) && p.applyExtra("health", "on", err), "replaced: turbo, then health");
    ackSet(toSet(), true);
    expect(p.failedKeys() == keyBit(AK_TURBO), "replaced: turbo on, health on");
  }
  for (const char *value : {"turbo", "mute", "quiet"}) {
    AcCommand c;
    expect(parseCommandField("fan", value, c, err), "failed: fan field");
    restartWith(CAPTURED_ON);
    expect(auxQueueCommand(c, err), "failed: fan field queued");
    toSet();
    silentFor(500);
    expect(p.failedKeys() == keyBit(AK_FAN), "failed: fan by field");
  }
  // A command of several fields (/api/cmd and MQTT): the other flag keeps its own name.
  {
    AcCommand c;
    expect(parseCommandField("fan", "turbo", c, err) && parseCommandField("mute", "off", c, err), "failed: two fields");
    restartWith(CAPTURED_ON);
    expect(auxQueueCommand(c, err), "failed: two fields queued");
    toSet();
    silentFor(500);
    expect(p.failedKeys() == (keyBit(AK_FAN) | keyBit(AK_MUTE)), "failed: fan and mute");
  }
  // Round 18 review X2: a switch field of the flag that came as the fan speed keeps its own name beside "fan", in
  // either order of the fields.
  const char *both[][4] = {{"fan", "turbo", "turbo", "off"}, {"turbo", "off", "fan", "turbo"},
                           {"fan", "turbo", "turbo", "on"},  {"fan", "mute", "mute", "off"},
                           {"mute", "off", "fan", "mute"},   {"fan", "quiet", "mute", "on"}};
  for (const auto &b : both) {
    AcCommand c;
    expect(parseCommandField(b[0], b[1], c, err) && parseCommandField(b[2], b[3], c, err), "failed: fan and switch");
    restartWith(CAPTURED_ON);
    expect(auxQueueCommand(c, err), "failed: fan and switch queued");
    toSet();
    silentFor(500);
    const ApiKey flag = std::string(b[1]) == "turbo" || std::string(b[3]) == "turbo" ? AK_TURBO : AK_MUTE;
    expect(p.failedKeys() == (keyBit(AK_FAN) | keyBit(flag)), "failed: the switch of the fan's flag is named too");
  }
  restartWith(CAPTURED_ON);
  expect(p.applyExtra("turbo", "on", err) && p.applyExtra("mute", "on", err), "failed: the switches");
  toSet();
  silentFor(500);
  expect(p.failedKeys() == (keyBit(AK_TURBO) | keyBit(AK_MUTE)), "failed: a switch keeps its own name");

  // Numbers: the frame's commands finish with the sequence while newer ones wait.
  restartWith(CAPTURED_ON);
  CommandSeq q;
  q.start(400);
  auto post = [&]() {
    const uint16_t n = q.take();
    p.numbered(n);
    q.poll(&p);
    return n;
  };
  expect(p.apply(warm, err), "stream: first");
  const uint16_t first = post();
  const std::vector<uint8_t> f = toSet();
  expect(p.apply(heat, err), "stream: second while the set frame is out");
  const uint16_t second = post();
  expect(q.done != first, "stream: not finished before the sequence ends");
  ackSet(f, true);
  feedCrc(CAPTURED_ON); runModule();
  q.poll(&p);
  expect(p.busy() && q.done == first, "stream: finished while the next is queued");
  ackSet(toSet(), true);
  feedCrc(CAPTURED_ON); runModule();
  q.poll(&p);
  expect(!p.busy() && q.done == second, "stream: the last");
  p.end();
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

// midea-props-design.md 25.1: in auto no set temperature is sent to an AUX unit.
static const char *AUTO_ON = "BB 00 07 00 00 00 0F 00 01 11 7F 12 8C 20 00 02 00 00 20 00 10 00 05";
static const char *AUTO_OFF = "BB 00 07 00 00 00 0F 00 01 11 7F 12 8C 20 00 02 00 00 00 00 10 00 05";
static const char *AUTO_TEXT = "no set temperature is sent in auto mode";
static const char *STORED_TEXT = "no set temperature while the stored mode is auto: name another mode";
// Ping, answer the small request with status, and return the set frame of what is queued.
static std::vector<uint8_t> setFrom(const char *status) {
  feed(PING); runModule();
  sent.clear();
  feedCrc(status); runModule();
  std::vector<uint8_t> f = sent;
  sent.clear();
  return f;
}
static void testAutoSetpoint() {
  AcProtocol &p = auxProtocol();
  String err;
  const uint32_t target = keyBit(AK_TARGET);
  expect(p.targetFixed(CL_AUTO) && !p.targetFixed(CL_COOL) && !p.targetFixed(CL_HEAT) && !p.targetFixed(CL_DRY) &&
             !p.targetFixed(CL_FAN) && !p.targetFixed(CL_OFF),
         "auto: the only mode in which no set temperature is sent");
  ClimateCommand warm, autoMode, autoWarm, coolWarm, coolMode, fanMode, off;
  warm.target = 22.0f;
  autoMode.mode = CL_AUTO;
  autoWarm.mode = CL_AUTO;
  autoWarm.target = 22.0f;
  coolWarm.mode = CL_COOL;
  coolWarm.target = 22.0f;
  coolMode.mode = CL_COOL;
  fanMode.mode = CL_FAN;
  off.mode = CL_OFF;

  restartWith(AUTO_ON);
  expect(!p.apply(warm, err) && !strcmp(err.c_str(), AUTO_TEXT) && !p.busy(), "auto: a set temperature is refused");
  expect(p.failedKeys() == 0, "auto: a refused command names nothing");
  expect(!p.apply(autoWarm, err) && !strcmp(err.c_str(), AUTO_TEXT), "auto: auto and a temperature refused");
  expect(p.apply(coolWarm, err), "auto: cool and a temperature taken");
  std::vector<uint8_t> f = setFrom(AUTO_ON);
  expect(f.size() == 25 && (f[15] & 0xE0) == MODE_COOL && (f[10] >> 3) + 8 == 22, "auto: cool at 22 goes out");

  restartWith(AUTO_OFF);
  expect(!p.apply(warm, err) && !strcmp(err.c_str(), STORED_TEXT), "auto, off: the stored mode's text");
  expect(!p.apply(autoWarm, err) && !strcmp(err.c_str(), AUTO_TEXT), "auto, off: switching on in auto");
  expect(p.apply(coolWarm, err), "auto, off: another mode with a temperature");

  restartWith(CAPTURED_ON);
  expect(!p.apply(autoWarm, err) && !strcmp(err.c_str(), AUTO_TEXT) && !p.busy(), "cool: auto with a temperature refused");
  expect(p.apply(warm, err), "cool: a temperature alone is taken");
  restartWith(CAPTURED_ON);
  expect(p.apply(autoMode, err) && !p.apply(warm, err), "queued auto: a temperature after it is refused");

  for (ClMode m : {CL_COOL, CL_HEAT, CL_DRY}) {
    ClimateCommand c;
    c.mode = m;
    c.target = 22.0f;
    restartWith(CAPTURED_ON);
    expect(p.apply(c, err), "cool, heat, dry: taken");
    f = setFrom(CAPTURED_ON);
    expect(f.size() == 25 && (f[10] >> 3) + 8 == 22 && p.failedKeys() == 0, "cool, heat, dry: sent");
  }

  // Before the first status the mode is not known: the command is queued and judged on the status that is read.
  auxProtocol().end();
  auxProtocol().begin();
  sent.clear();
  expect(p.apply(warm, err), "no status yet: a temperature is queued");
  f = setFrom(AUTO_ON);
  expect(f.size() == 25 && (f[10] >> 3) + 8 == 23, "no status yet, then auto: the frame keeps the unit's value");
  expect(p.failedKeys() == target && p.replacedKeys() == 0, "no status yet, then auto: target is named");
  auxProtocol().end();
  auxProtocol().begin();
  sent.clear();
  expect(!p.apply(autoWarm, err) && !strcmp(err.c_str(), AUTO_TEXT), "no status yet: a named auto mode is judged");

  // The remote turns the unit to auto between the command and the frame.
  restartWith(CAPTURED_ON);
  expect(p.apply(warm, err), "turned auto: taken in cool");
  f = setFrom(AUTO_ON);
  expect(f.size() == 25 && (f[10] >> 3) + 8 == 23 && p.failedKeys() == target, "turned auto: target is named");

  // A later command of the same frame turns the mode.
  for (const ClimateCommand *later : {&autoMode, &fanMode}) {
    restartWith(CAPTURED_ON);
    expect(p.apply(coolWarm, err) && p.apply(*later, err), "mode after a temperature: taken");
    ackSet(setFrom(CAPTURED_ON), true);
    expect(p.failedKeys() == target && p.replacedKeys() == target, "mode after a temperature: target is replaced");
  }
  restartWith(CAPTURED_ON);
  expect(p.apply(coolWarm, err) && p.apply(autoMode, err) && p.apply(coolMode, err), "auto and back to cool");
  f = setFrom(CAPTURED_ON);
  expect(f.size() == 25 && (f[10] >> 3) + 8 == 22 && p.failedKeys() == 0, "auto and back to cool: nothing lost");

  // The restore after a self clean of a unit that ran in auto.
  restartWith(AUTO_ON);
  feed(PING); runModule();
  RestoreSnap snap = {};
  expect(p.restoreSnapshot(snap) && snap.mode == CL_AUTO, "restore: snapshot in auto");
  restartWith(AUTO_OFF);
  expect(p.restoreApply(snap, err), "restore: an auto snapshot is accepted");
  f = setFrom(AUTO_OFF);
  expect(f.size() == 25 && (f[15] & 0xE0) == MODE_AUTO && (f[18] & 0x20) && p.failedKeys() == 0,
         "restore: auto, on, and no set temperature");
  p.end();
}

// midea-props-design.md 25.7: "Unit holds its own temperature in AUTO" switched off, a set temperature goes to the unit
// in auto as in any mode. On (every case above) is the default.
static void autoSends(bool send) {
  if (send) memcpy(cfg.aux_auto_mark, AUX_AUTO_SEND, 3);
  else memset(cfg.aux_auto_mark, 0, 3);
}
static void testAutoSetpointSent() {
  AcProtocol &p = auxProtocol();
  String err;
  ClimateCommand warm, autoMode, autoWarm, coolWarm, fanMode;
  warm.target = 22.0f;
  autoMode.mode = CL_AUTO;
  autoWarm.mode = CL_AUTO;
  autoWarm.target = 22.0f;
  coolWarm.mode = CL_COOL;
  coolWarm.target = 22.0f;
  fanMode.mode = CL_FAN;

  autoSends(true);
  expect(!p.targetFixed(CL_AUTO), "setting off: no fixed mode");
  expect(apiCapabilitiesJson(&p, {}).find("fixed_modes") == std::string::npos, "setting off: not in the capabilities");

  for (const char *status : {AUTO_ON, AUTO_OFF}) {
    restartWith(status);
    expect(p.apply(warm, err), "setting off: a temperature in auto is taken");
    std::vector<uint8_t> f = setFrom(status);
    expect(f.size() == 25 && (f[15] & 0xE0) == MODE_AUTO && (f[10] >> 3) + 8 == 22 && !(f[12] & 0x80) &&
               p.failedKeys() == 0,
           "setting off: it is in the frame");
  }

  restartWith(CAPTURED_ON);
  expect(p.apply(autoWarm, err), "setting off: auto and a temperature taken");
  std::vector<uint8_t> f = setFrom(CAPTURED_ON);
  expect(f.size() == 25 && (f[15] & 0xE0) == MODE_AUTO && (f[10] >> 3) + 8 == 22, "setting off: both go out");

  restartWith(CAPTURED_ON);
  expect(p.apply(coolWarm, err) && p.apply(autoMode, err), "setting off: auto after a temperature");
  ackSet(setFrom(CAPTURED_ON), true);
  expect(p.failedKeys() == 0 && p.replacedKeys() == 0, "setting off: the temperature is not replaced");

  restartWith(CAPTURED_ON);
  expect(p.apply(coolWarm, err) && p.apply(fanMode, err), "setting off: fan after a temperature");
  ackSet(setFrom(CAPTURED_ON), true);
  expect(p.failedKeys() == keyBit(AK_TARGET) && p.replacedKeys() == keyBit(AK_TARGET),
         "setting off: fan mode still replaces it");
  restartWith(CAPTURED_ON);
  expect(p.apply(fanMode, err) && !p.apply(warm, err) && !strcmp(err.c_str(), "no set temperature in fan mode"),
         "setting off: fan mode still refuses one");

  // The restore of a unit that ran in auto carries the temperature of the snapshot, not the one the unit reads then.
  restartWith(AUTO_ON);
  feed(PING); runModule();
  RestoreSnap snap = {};
  expect(p.restoreSnapshot(snap) && snap.mode == CL_AUTO, "setting off: snapshot in auto");
  static const char *AUTO_OFF_16 = "BB 00 07 00 00 00 0F 00 01 11 47 12 8C 20 00 02 00 00 00 00 10 00 05";
  restartWith(AUTO_OFF_16);
  expect(p.restoreApply(snap, err), "setting off: restore accepted");
  f = setFrom(AUTO_OFF_16);
  expect(f.size() == 25 && (f[15] & 0xE0) == MODE_AUTO && (f[10] >> 3) + 8 == 23 && (f[12] & 0x80) &&
             p.failedKeys() == 0,
         "setting off: the restore carries 23.5");

  // Queued while off, switched on before the frame is built: judged then.
  restartWith(AUTO_ON);
  expect(p.apply(warm, err), "setting off: queued");
  autoSends(false);
  f = setFrom(AUTO_ON);
  expect(f.size() == 25 && (f[10] >> 3) + 8 == 23 && p.failedKeys() == keyBit(AK_TARGET),
         "switched on before the frame: left out and named");
  p.end();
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
  expect(isnan(s.room) && isnan(s.outdoor) && !s.errorKnown, "no big status yet: no error code is known");

  feed("BB 00 07 00 00 00 19 00 01 21 E0 39 00 02 54 36 36 36 36 64 28 28 2B 39 00 00 AB 2D 00 00 00 03 00 84 3F");
  runModule();
  expect(fabsf(p.state().room - 22.3f) < 0.01f && fabsf(p.state().outdoor - 8.0f) < 0.01f, "room and outdoor");
  {  // An old big status is not served as current: no temperatures, the error code unknown (auxBigFresh).
    const uint32_t at = fake_ms;
    fake_ms = auxState().big_ms + 3 * cfg.poll_ms;
    expect(p.state().errorKnown && !isnan(p.state().room), "big status three polls old: current");
    fake_ms++;
    expect(!p.state().errorKnown && isnan(p.state().room) && isnan(p.state().outdoor), "an older one: unknown");
    expect(p.state().valid && p.state().mode == CL_COOL && p.state().target == 23.5f, "the short status's stay");
    fake_ms = at;
  }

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

// The restore after a self clean: off, clean, and the settings back.
static void testRestore() {
  AcProtocol &p = auxProtocol();
  String err;
  expect(p.restoreSupported() && p.cleanNeedsOff(), "restore is on, with a power off first");
  uint32_t minS = 0, maxS = 0;
  p.cleanDuration(minS, maxS);
  expect(minS == 60 * 60 && maxS == 95 * 60, "duration limits");

  restartWith(CAPTURED_ON);
  feed("BB 00 01 00 00 00 00 00 43 FF"); runModule();
  sent.clear();
  RestoreSnap snap = {};
  expect(p.restoreSnapshot(snap) && snap.proto == PROTO_AUX && snap.mode == CL_COOL, "snapshot while on");
  expect(p.remoteMinutes() == 12, "IR minute counter: body byte 4 bits 0-5");
  expect(p.selfCleanRunning() == 0, "not cleaning");
  // Off, as the scheduler sends it: the captured settings without the power bit.
  restartWith(CAPTURED_ON);
  feed("BB 00 01 00 00 00 00 00 43 FF"); runModule();
  sent.clear();
  ClimateCommand off;
  off.mode = CL_OFF;
  expect(p.apply(off, err), "off queued");
  expect(!auxPendingState().power, "off");
  expectSet(CAPTURED_ON, "BB 00 06 80 00 00 0F 00 01 01 7F 12 8C 20 00 22 00 00 00 00 10 00 05", "power off set frame");
  restartWith(CAPTURED_OFF);
  feed("BB 00 01 00 00 00 00 00 43 FF"); runModule();
  sent.clear();
  RestoreSnap none = {};
  expect(!p.restoreSnapshot(none), "no snapshot of an off unit");
  expect(p.startSelfClean(err), "clean queued once off");
  expectSet(CAPTURED_OFF, "BB 00 06 80 00 00 0F 00 01 01 7F 12 8C 20 00 22 00 00 04 00 10 00 05", "clean bit, power off");
  expect(p.selfCleanOutcome() == CSEND_SENT, "sent");

  restartWith("BB 00 07 00 00 00 0F 00 01 11 7F 12 8C 20 00 22 00 00 04 00 10 00 05");
  feed("BB 00 01 00 00 00 00 00 43 FF"); runModule();
  expect(p.selfCleanRunning() == 1, "clean bit with power off: running");
  expect(p.restoreApply(snap, err), "restore queued");
  const AcState &want = auxPendingState();
  expect(want.power && want.mode == MODE_COOL && want.setpoint == 23.5f && want.fan == FAN_HIGH && !want.turbo &&
             !want.mute && want.hlouver == 0x00 && want.display && !want.clean,
         "the settings of the snapshot");

  // Turbo, mute and mildew come back with the fan speed set; a power limit is left out while no big status has said
  // inverter, so that the rest is not refused with it.
  for (int quiet = 0; quiet < 2; quiet++) {
    restartWith(CAPTURED_OFF);
    feed("BB 00 01 00 00 00 00 00 43 FF"); runModule();
    RestoreSnap s = snap;
    s.data[2] = FAN_LOW;                      // fan (proto_aux.cpp, SnapAt)
    s.data[3] = quiet ? 0x10 | 0x02 : 0x10 | 0x01;  // mildew with mute or turbo, display off
    s.data[5] = 0x80 | 50;                    // power limit on at 50 %
    expect(!auxState().big_valid && p.restoreApply(s, err), "restore before a big status");
    const AcState &got = auxPendingState();
    expect(got.power && got.mildew && got.fan == FAN_LOW && got.turbo == !quiet && got.mute == (quiet != 0) &&
               !got.display,
           "every setting of the snapshot set");
  }

  // 72 F and 74 F.
  tplDumpModule(p);

  restartWith(CAPTURED_ON);
  AcCommand c;
  c.setpoint = 22.2222f;
  expect(auxQueueCommand(c, err) && auxPendingState().setpoint == 22.0f, "72 F as 22.0");
  c.setpoint = 23.3333f;
  expect(auxQueueCommand(c, err) && auxPendingState().setpoint == 23.5f, "74 F as 23.5");
}

// The status CAPTURED_OFF with the body as toSet() gives it on CAPTURED_ON, but for the power bit.
static std::vector<uint8_t> setOn(const char *status) {
  feed(PING); runModule();
  sent.clear();
  feedCrc(status); runModule();
  std::vector<uint8_t> f = sent;
  sent.clear();
  return f;
}
// One command of a test: a setting of the unit by key and value, or "mode", "fan", "swing" or "power" through apply().
struct Cmd {
  const char *key, *value;
};
static bool give(const Cmd &c) {
  AcProtocol &p = auxProtocol();
  String err;
  ClimateCommand n;
  const std::string k = c.key, v = c.value;
  if (k == "mode") n.mode = v == "off" ? CL_OFF : v == "cool" ? CL_COOL : v == "dry" ? CL_DRY : v == "heat" ? CL_HEAT : CL_FAN;
  else if (k == "fan") n.fan = v == "low" ? CF_LOW : v == "turbo" ? CF_TURBO : CF_QUIET;
  else if (k == "swing") n.swing = v == "off" ? CS_OFF : v == "vertical" ? CS_VERTICAL : v == "horizontal" ? CS_HORIZONTAL : CS_BOTH;
  else if (k == "target") n.target = 20.0f;
  else if (k == "power") n.power = 1;
  else return p.applyExtra(c.key, c.value, err);
  return p.apply(n, err);
}

// midea-props-design.md, Addendum 18 and its resolutions: every place where one setting turns another off in the set
// frame of this module (inventory A1..A13, C1, C2, C3, C5), and what is named for it.
static void testExclusions() {
  AcProtocol &p = auxProtocol();
  String err;
  const uint32_t turbo = keyBit(AK_TURBO), mute = keyBit(AK_MUTE), sleep = keyBit(AK_SLEEP),
                 health = keyBit(AK_HEALTH), fan = keyBit(AK_FAN), clean = keyBit(AK_CLEAN),
                 mildew = keyBit(AK_MILDEW), swing = keyBit(AK_SWING), louver = keyBit(AK_VERTICAL_LOUVER);
  struct Case {
    const char *what, *status;
    std::vector<Cmd> cmds;
    uint32_t gone;        // error_keys and replaced_keys after the acknowledged frame
    int at, mask, value;  // frame body byte at, masked, has to be value
  };
  const std::vector<Case> cases = {
      {"A1 mode after power off", CAPTURED_ON, {{"mode", "off"}, {"mode", "cool"}}, 0, 10, 0x20, 0x20},
      {"A2 turbo, mode dry", CAPTURED_ON, {{"turbo", "on"}, {"mode", "dry"}}, turbo, 6, 0x40, 0},
      {"A2 sleep, mode dry", CAPTURED_ON, {{"sleep", "on"}, {"mode", "dry"}}, sleep, 7, 0x04, 0},
      {"A2 fan turbo, mode dry", CAPTURED_ON, {{"fan", "turbo"}, {"mode", "dry"}}, fan, 6, 0x40, 0},
      {"A3 sleep, mode fan", CAPTURED_ON, {{"sleep", "on"}, {"mode", "fan"}}, sleep, 7, 0x04, 0},
      {"A4 set point, then fan mode: the set point is replaced", CAPTURED_ON, {{"target", ""}, {"mode", "fan"}},
       keyBit(AK_TARGET), 2, 0xF8, 12 << 3},
      {"A5 turbo, fan low", CAPTURED_ON, {{"turbo", "on"}, {"fan", "low"}}, turbo, 6, 0xC0, 0},
      {"A5 mute, fan low", CAPTURED_ON, {{"mute", "on"}, {"fan", "low"}}, mute, 5, 0xE0, FAN_LOW},
      {"A6 mute, turbo", CAPTURED_ON, {{"mute", "on"}, {"turbo", "on"}}, mute, 6, 0xC0, 0x40},
      {"A6 fan quiet, turbo", CAPTURED_ON, {{"fan", "quiet"}, {"turbo", "on"}}, fan, 6, 0xC0, 0x40},
      {"A6 C2 fan low, turbo", CAPTURED_ON, {{"fan", "low"}, {"turbo", "on"}}, fan, 6, 0xC0, 0x40},
      {"A7 turbo, mute", CAPTURED_ON, {{"turbo", "on"}, {"mute", "on"}}, turbo, 6, 0xC0, 0x80},
      {"A7 fan turbo, mute", CAPTURED_ON, {{"fan", "turbo"}, {"mute", "on"}}, fan, 6, 0xC0, 0x80},
      {"A8 health, sleep", CAPTURED_ON, {{"health", "on"}, {"sleep", "on"}}, health, 10, 0x02, 0},
      {"A9 turbo, health", CAPTURED_ON, {{"turbo", "on"}, {"health", "on"}}, turbo, 6, 0xC0, 0},
      {"A9 mute, health", CAPTURED_ON, {{"mute", "on"}, {"health", "on"}}, mute, 6, 0xC0, 0},
      {"A9 sleep, health", CAPTURED_ON, {{"sleep", "on"}, {"health", "on"}}, sleep, 7, 0x04, 0},
      {"A9 fan turbo, health", CAPTURED_ON, {{"fan", "turbo"}, {"health", "on"}}, fan, 6, 0xC0, 0},
      {"A10 mildew, clean", CAPTURED_OFF, {{"mildew", "on"}, {"clean", "on"}}, mildew, 12, 0x08, 0},
      {"A11 clean, mildew", CAPTURED_OFF, {{"clean", "on"}, {"mildew", "on"}}, clean, 10, 0x04, 0},
      {"A12 clean, power on", CAPTURED_OFF, {{"clean", "on"}, {"power", "on"}}, clean, 10, 0x24, 0x20},
      {"A12 C3 clean, mode cool", CAPTURED_OFF, {{"clean", "on"}, {"mode", "cool"}}, clean, 10, 0x24, 0x20},
      {"A13 health, mode off", CAPTURED_ON, {{"health", "on"}, {"mode", "off"}}, 0, 10, 0x22, 0x02},
      {"Q1 turbo on, fan turbo, fan low", CAPTURED_ON, {{"turbo", "on"}, {"fan", "turbo"}, {"fan", "low"}}, turbo, 6, 0xC0, 0},
      {"Q1 mute on, fan quiet, fan low", CAPTURED_ON, {{"mute", "on"}, {"fan", "quiet"}, {"fan", "low"}}, mute, 6, 0xC0, 0},
      {"Q2 sleep on and off, health", CAPTURED_ON, {{"sleep", "on"}, {"sleep", "off"}, {"health", "on"}}, 0, 10, 0x02, 0x02},
      {"Q5 turbo, fan low, turbo", CAPTURED_ON, {{"turbo", "on"}, {"fan", "low"}, {"turbo", "on"}}, fan, 6, 0xC0, 0x40},
      {"fan low, turbo on and off", CAPTURED_ON, {{"fan", "low"}, {"turbo", "on"}, {"turbo", "off"}}, 0, 5, 0xE0, FAN_LOW},
      {"fan turbo, turbo off", CAPTURED_ON, {{"fan", "turbo"}, {"turbo", "off"}}, fan, 6, 0x40, 0},
      {"C1 louver, swing vertical", CAPTURED_ON, {{"vertical_louver", "3"}, {"swing", "vertical"}}, louver, 2, 0x07, 0},
      {"C1 swing vertical, louver", CAPTURED_ON, {{"swing", "vertical"}, {"vertical_louver", "3"}}, swing, 2, 0x07, 3},
      {"C1 swing both, louver", CAPTURED_ON, {{"swing", "both"}, {"vertical_louver", "3"}}, swing, 2, 0x07, 3},
      {"C1 louver kept by swing horizontal", CAPTURED_ON, {{"vertical_louver", "3"}, {"swing", "horizontal"}}, 0, 2, 0x07, 3},
      {"C1 louver kept by swing off", CAPTURED_ON, {{"vertical_louver", "3"}, {"swing", "off"}}, 0, 2, 0x07, 3},
      {"C1 swing horizontal, louver", CAPTURED_ON, {{"swing", "horizontal"}, {"vertical_louver", "3"}}, 0, 2, 0x07, 3},
      // Round 22: a self clean that a later command ends on a unit that is on, and one its own "off" takes back.
      {"C3 unit on: off, clean, cool", CAPTURED_ON, {{"mode", "off"}, {"clean", "on"}, {"mode", "cool"}}, clean, 10, 0x24, 0x20},
      {"A11 unit on: off, clean, mildew", CAPTURED_ON, {{"mode", "off"}, {"clean", "on"}, {"mildew", "on"}}, clean, 10, 0x04, 0},
      {"clean on, clean off", CAPTURED_OFF, {{"clean", "on"}, {"clean", "off"}}, 0, 10, 0x04, 0},
      {"clean on, clean off, power on", CAPTURED_OFF, {{"clean", "on"}, {"clean", "off"}, {"power", "on"}}, 0, 10, 0x24, 0x20},
      {"mildew on, clean on, clean off", CAPTURED_OFF, {{"mildew", "on"}, {"clean", "on"}, {"clean", "off"}}, mildew, 12, 0x08, 0},
  };
  for (const Case &c : cases) {
    restartWith(c.status);
    for (const Cmd &cmd : c.cmds) expect(give(cmd), c.what);
    const std::vector<uint8_t> f = setOn(c.status);
    expect(f.size() == 25 && (f[8 + c.at] & c.mask) == c.value, c.what);
    ackSet(f, true);
    expect(p.failedKeys() == c.gone && p.replacedKeys() == c.gone, c.what);
    expect(auxStats().cmd_ok > 0, c.what);
  }

  // The remote's doing is no replacement: the set point in a fan mode it set, health once it switched the unit off.
  restartWith(CAPTURED_ON);
  expect(give({"health", "on"}), "health taken");
  setOn(CAPTURED_OFF);
  expect(p.failedKeys() == health && p.replacedKeys() == 0, "A13: left out after the remote switched off, not replaced");

  // Round 22: the schedule's own clean that a command takes the place of is named failed and not replaced
  // (resolution 5); with a user's clean beside it, the user's is named replaced.
  for (bool userToo : {false, true}) {
    restartWith(CAPTURED_OFF);
    feed(PING); runModule();
    expect(p.startSelfClean(err) && (!userToo || give({"clean", "on"})) && give({"mode", "cool"}), "scheduled clean");
    setOn(CAPTURED_OFF);
    expect(p.failedKeys() == clean && p.replacedKeys() == (userToo ? clean : 0), "scheduled clean is not replaced");
  }

  // A setting that was confirmed is not waiting any more (C10).
  restartWith(CAPTURED_ON);
  expect(give({"turbo", "on"}), "turbo");
  ackSet(toSet(), true);
  expect(give({"fan", "low"}), "fan low after it");
  ackSet(toSet(), true);
  expect(p.failedKeys() == 0 && p.replacedKeys() == 0, "nothing named for a confirmed setting");

  // A newer command of the setting ends the name; its own failure is then no replacement.
  restartWith(CAPTURED_ON);
  expect(give({"turbo", "on"}) && give({"fan", "low"}), "replaced");
  ackSet(toSet(), true);
  expect(p.replacedKeys() == turbo && give({"turbo", "on"}) && p.replacedKeys() == 0, "a newer command clears it");
  toSet();
  fake_ms += 500;
  runModule();
  expect(p.failedKeys() == turbo && p.replacedKeys() == 0, "unconfirmed, not replaced");

  // C5: the fields of one command (/api/cmd, MQTT) as the frame settles them.
  struct One {
    const char *what, *first, *firstValue, *second, *secondValue;
    uint32_t gone;
  };
  const One ones[] = {
      {"turbo=on&fan=low", "turbo", "on", "fan", "low", fan},
      {"turbo=on&mute=on", "turbo", "on", "mute", "on", turbo},
      {"health=on&sleep=on", "health", "on", "sleep", "on", sleep},
      {"mode=dry&sleep=on", "mode", "dry", "sleep", "on", 0},
      {"fan=turbo&turbo=off", "fan", "turbo", "turbo", "off", fan},
      {"vertical_louver=3&swing=vertical", "vertical_louver", "3", "swing", "vertical", louver},
      {"swing=vertical&vertical_louver=3", "swing", "vertical", "vertical_louver", "3", swing},
      {"swing=off&vertical_louver=5", "swing", "off", "vertical_louver", "5", 0},
  };
  for (const One &o : ones) {
    restartWith(CAPTURED_ON);
    AcCommand a;
    expect(parseCommandField(o.first, o.firstValue, a, err) && parseCommandField(o.second, o.secondValue, a, err) &&
               auxQueueCommand(a, err), o.what);
    ackSet(toSet(), true);
    expect(p.failedKeys() == o.gone && p.replacedKeys() == o.gone, o.what);
  }
  restartWith(CAPTURED_ON);
  AcCommand a;
  expect(parseCommandField("swing", "both", a, err) && auxQueueCommand(a, err), "swing by name");
  toSet();
  fake_ms += 500;
  runModule();
  expect(p.failedKeys() == swing, "swing by /api/cmd or MQTT is one setting");
  p.end();
}

// ---- The command sequence test (pairs.h).
static std::string bodyHex(const std::vector<uint8_t> &body) {
  std::string s = "BB 00 07 00 00 00 0F 00";
  char b[4];
  for (uint8_t v : body) {
    snprintf(b, sizeof(b), " %02X", v);
    s += b;
  }
  return s;
}
static bool giveItem(const PairItem &c) {
  const std::string &k = c.key, &v = c.value;
  AcProtocol &p = auxProtocol();
  String err;
  ClimateCommand n;
  if (k == "selfclean") return p.startSelfClean(err);
  if (k == "mode")
    n.mode = v == "off" ? CL_OFF : v == "auto" ? CL_AUTO : v == "cool" ? CL_COOL : v == "dry" ? CL_DRY
             : v == "heat" ? CL_HEAT : CL_FAN;
  else if (k == "fan")
    n.fan = v == "auto" ? CF_AUTO : v == "low" ? CF_LOW : v == "medium" ? CF_MEDIUM : v == "high" ? CF_HIGH
            : v == "turbo" ? CF_TURBO : CF_QUIET;
  else if (k == "swing") n.swing = v == "off" ? CS_OFF : v == "vertical" ? CS_VERTICAL : v == "horizontal" ? CS_HORIZONTAL : CS_BOTH;
  else if (k == "target") n.target = static_cast<float>(atof(v.c_str()));
  else if (k == "power" && v == "on") n.power = 1;
  else if (k == "power") n.mode = CL_OFF;
  else return p.applyExtra(c.key.c_str(), c.value.c_str(), err);
  return p.apply(n, err);
}
// Whether the set frame's body b holds the value of c (the bits of applyCommand, src/acaux.cpp).
static bool holds(const uint8_t *b, const PairItem &c) {
  const std::string &k = c.key, &v = c.value;
  const bool power = b[10] & 0x20, turbo = b[6] & 0x40, mute = b[6] & 0x80;
  if (k == "mode") {
    if (v == "off") return !power;
    const uint8_t m = v == "auto" ? MODE_AUTO : v == "cool" ? MODE_COOL : v == "dry" ? MODE_DRY : v == "heat" ? MODE_HEAT : MODE_FAN;
    return power && (b[7] & 0xE0) == m;
  }
  if (k == "power") return power == (v == "on");
  if (k == "fan") {
    if (v == "turbo") return turbo;
    if (v == "quiet") return mute;
    const uint8_t f = v == "auto" ? FAN_AUTO : v == "low" ? FAN_LOW : v == "medium" ? FAN_MEDIUM : FAN_HIGH;
    return !turbo && !mute && (b[5] & 0xE0) == f;
  }
  if (k == "swing") {
    const bool vs = !(b[2] & 0x07), hs = !(b[3] & 0xE0);
    return vs == (v == "vertical" || v == "both") && hs == (v == "horizontal" || v == "both");
  }
  if (k == "target") {
    // In auto and fan mode the unit does not use the set temperature, whatever the frame's bits say.
    const uint8_t m = b[7] & 0xE0;
    return m != MODE_AUTO && m != MODE_FAN && (b[2] >> 3) + 8 == atoi(v.c_str());
  }
  if (k == "vertical_louver") return (b[2] & 0x07) == atoi(v.c_str());
  if (k == "power_limit_value") return (b[13] & 0x7F) == atoi(v.c_str());
  bool on = false;
  if (k == "turbo") on = turbo;
  else if (k == "mute") on = mute;
  else if (k == "sleep") on = b[7] & 0x04;
  else if (k == "fahrenheit") on = b[7] & 0x02;
  else if (k == "health") on = b[10] & 0x02;
  else if (k == "clean") on = b[10] & 0x04;
  else if (k == "mildew") on = b[12] & 0x08;
  else if (k == "display") on = b[12] & 0x10;
  else if (k == "power_limit") on = b[13] & 0x80;
  return on == (v == "on");
}
static void testPairs() {
  enum { COOL, FAN, HEAT, OFF };
  static const PairCase CASES[] = {
      // A1: a chosen mode switches a waiting power off back on; the two are one setting.
      {COOL, "power=off mode=heat", "", ""},
      {COOL, "mode=heat power=off", "", ""},
      // A2: mode dry turns turbo and sleep off.
      {COOL, "turbo=on mode=dry", "turbo", "turbo"},
      {COOL, "mode=dry turbo=on", "", ""},
      {COOL, "sleep=on mode=dry", "sleep", "sleep"},
      {COOL, "mode=dry sleep=on", "", ""},
      {COOL, "fan=turbo mode=dry", "fan", "fan"},
      {COOL, "mode=dry fan=turbo", "", ""},
      {COOL, "sleep=off mode=dry", "", ""},
      // A3: mode fan turns sleep off.
      {COOL, "sleep=on mode=fan", "sleep", "sleep"},
      {COOL, "mode=fan sleep=on", "", ""},
      // A4: fan mode has no set temperature.
      {COOL, "target=20 mode=fan", "target", "target"},
      {COOL, "mode=fan target=20", nullptr, nullptr},
      // No set temperature is sent in auto.
      {COOL, "target=20 mode=auto", "target", "target"},
      {COOL, "mode=auto target=20", nullptr, nullptr},
      {FAN, "target=20 mode=cool", nullptr, "target=20"},
      {FAN, "mode=cool target=20", "", ""},
      // A5: a fan speed turns turbo and mute off (C2: a switch over a waiting fan speed).
      {COOL, "turbo=on fan=low", "turbo", "turbo"},
      {COOL, "fan=low turbo=on", "fan", "fan"},
      {COOL, "mute=on fan=high", "mute", "mute"},
      {COOL, "fan=high mute=on", "fan", "fan"},
      {COOL, "turbo=off fan=low", "", ""},
      // A6, A7: turbo and mute end each other, also as fan values.
      {COOL, "mute=on turbo=on", "mute", "mute"},
      {COOL, "turbo=on mute=on", "turbo", "turbo"},
      {COOL, "fan=quiet turbo=on", "fan", "fan"},
      {COOL, "turbo=on fan=quiet", "turbo", "turbo"},
      {COOL, "fan=turbo mute=on", "fan", "fan"},
      {COOL, "mute=on fan=turbo", "mute", "mute"},
      {COOL, "turbo=off mute=on", "", ""},
      // A8, A9: sleep and health; health ends turbo, mute and sleep.
      {COOL, "health=on sleep=on", "health", "health"},
      {COOL, "sleep=on health=on", "sleep", "sleep"},
      {COOL, "turbo=on health=on", "turbo", "turbo"},
      {COOL, "health=on turbo=on", "", ""},
      {COOL, "mute=on health=on", "mute", "mute"},
      {COOL, "health=on mute=on", "", ""},
      {COOL, "fan=quiet health=on", "fan", "fan"},
      {COOL, "health=on fan=turbo", "", ""},
      {COOL, "health=off sleep=on", "", ""},
      // A10, A11: clean and mildew end each other.
      {OFF, "mildew=on clean=on", "mildew", "mildew"},
      {OFF, "clean=on mildew=on", "clean", "clean"},
      {OFF, "mildew=off clean=on", "", ""},
      {OFF, "clean=on clean=off", "", ""},
      // A12: power on ends a self clean; C3: a mode that leaves "power" unset switches on as well.
      {OFF, "clean=on power=on", "clean", "clean"},
      {OFF, "power=on clean=on", nullptr, nullptr},
      {OFF, "clean=on mode=cool", "clean", "clean"},
      {COOL, "mode=off clean=on mode=cool", "clean", "clean"},
      // A13: health only on a unit that is on.
      {COOL, "health=on power=off", "", ""},
      {COOL, "power=off health=on", nullptr, nullptr},
      {COOL, "mode=off fan=turbo health=on", nullptr, nullptr},
      // C1: swing and vertical_louver, of which the later one stands.
      {COOL, "swing=vertical vertical_louver=3", "swing", "swing"},
      {COOL, "vertical_louver=3 swing=vertical", "vertical_louver", "vertical_louver"},
      {COOL, "swing=off vertical_louver=0", "swing", "swing"},
      {COOL, "vertical_louver=0 swing=off", "vertical_louver", "vertical_louver"},
      {COOL, "vertical_louver=3 swing=off", "", ""},
      {COOL, "swing=off vertical_louver=3", "", ""},
      // C17: a scheduled self clean: a command that takes its place is not a replacement; its own "off" takes it back.
      {OFF, "selfclean=now power=on", "clean", ""},
      {OFF, "selfclean=now clean=off", "", ""},
      // Own values taken back, and keys beside the exclusions.
      {COOL, "turbo=on turbo=off", "", ""},
      {COOL, "display=off power=off", "", ""},
      {COOL, "power_limit=off power_limit_value=50", "", ""},
      {COOL, "fahrenheit=off swing=both", "", ""},
      // Three commands and fan first.
      {COOL, "turbo=on fan=turbo fan=low", "turbo", "turbo"},
      {COOL, "fan=turbo turbo=on fan=low", "turbo", "turbo"},
      {COOL, "mute=on fan=quiet fan=low", "mute", "mute"},
      {COOL, "turbo=on fan=low turbo=on", "fan", "fan"},
      {COOL, "sleep=on sleep=off health=on", "", ""},
      {COOL, "fan=low turbo=on mode=dry", "turbo", "turbo"},
      {COOL, "fan=quiet sleep=on health=on", "fan sleep", "fan sleep"},
      {COOL, "fan=turbo mode=off fan=low", "", ""},
      {COOL, "fan=turbo turbo=off", "fan", "fan"},
      {COOL, "fan=turbo turbo=off turbo=on", "", ""},
  };
  // The captured body (power on, cool) with the mode byte of another state, and powered off.
  const std::vector<uint8_t> captured = hx(CAPTURED_ON);
  std::vector<uint8_t> on(captured.begin() + 8, captured.end());
  struct { const char *name; uint8_t mode, power; } STATES[] = {
      {"aux cool", MODE_COOL, 0x20}, {"aux fan", MODE_FAN, 0x20}, {"aux heat", MODE_HEAT, 0x20}, {"aux off", MODE_COOL, 0}};
  int runs = 0, broken = 0;
  for (const PairCase &pc : CASES) {
    const auto &st = STATES[pc.state];
    std::vector<uint8_t> body = on;
    body[7] = (body[7] & ~0xE0) | st.mode;
    body[10] = (body[10] & ~0x20) | st.power;
    const std::string status = bodyHex(body);
    runs++;
    broken += pairCheck(st.name, pc, false, [&](const PairSeq &s) {
      PairOutcome o;
      restartWith(status.c_str());
      // An inverter unit, so that the power limit is taken (the captured big status of the decode test).
      feed("BB 00 07 00 00 00 19 00 01 21 E0 39 00 02 54 36 36 36 36 64 28 28 2B 39 00 00 AB 2D 00 00 00 03 00 84 3F");
      feed(PING);
      runModule();
      sent.clear();
      pairGive(o, s, giveItem);
      if (!o.accepted) return o;
      runModule();
      sent.clear();
      feedCrc(status.c_str());
      runModule();
      if (sent.size() != 25) {
        printf("PAIR %s: no set frame\n", st.name);
        o.accepted = false;
        fails++;
        return o;
      }
      for (const PairItem &c : s) o.carried.push_back(holds(sent.data() + 8, c));
      o.failed = auxProtocol().failedKeys();
      o.replaced = auxProtocol().replacedKeys();
      return o;
    });
  }
  printf("aux sequences: %d run, %d rules broken\n", runs, broken);
  expect(broken == 0 && runs <= 90, "sequences: every loss is named, within the test budget");
  auxProtocol().end();
}

// The frame log: nothing before auxLogBegin() and after auxLogRelease(); with it the last 48 frames. Ends with the log
// allocated and empty, for the tests that follow.
static void testLog() {
  auxLogRelease();
  const uint8_t one[2] = {1, 2};
  auxLogRaw('B', one, 2);
  expect(auxLogCount() == 0, "no log, nothing recorded");
  auxLogBegin();
  for (uint8_t i = 0; i < 50; i++) auxLogRaw('B', &i, 1);
  expect(auxLogCount() == 48 && auxLogAt(0).data[0] == 2 && auxLogAt(47).data[0] == 49, "the last 48 frames");
  auxLogRelease();
  auxLogRaw('B', one, 2);
  expect(auxLogCount() == 0, "released, nothing recorded");
  auxLogBegin();
  expect(auxLogCount() == 0, "a new log is empty");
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
  testLog();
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
  testAutoSetpoint();
  testAutoSetpointSent();
  testSelfClean();
  testSendRules();
  testRestore();
  testBusy();
  testFailedKeys();
  testExclusions();
  testSlowPass();
  testPairs();

  printf("%d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
