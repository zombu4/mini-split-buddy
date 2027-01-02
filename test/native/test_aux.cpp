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
#include <algorithm>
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
// The queries the engine sends unasked (the factory module's bytes). For the groups
// that test something else they are kept out of `sent`; testFactory keeps them.
static const char *Q10 = "BB 00 06 80 01 00 02 00 10 01 2B 7E";
static const char *Q20 = "BB 00 06 80 00 00 02 00 20 01 1C 7E";
static std::vector<uint8_t> hx(const char *s);
static bool hideQueries = true;
size_t acUartWrite(const uint8_t *b, size_t n) {
  const std::vector<uint8_t> f(b, b + n);
  if (!hideQueries || (f != hx(Q10) && f != hx(Q20))) sent.insert(sent.end(), b, b + n);
  return n;
}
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

static const char *PING = "BB 00 01 00 00 00 00 00 43 FF";
// The factory module's ping answer (0801d31a).
static const char *PING_REPLY = "BB 00 01 80 00 00 02 00 04 01 3D 7E";
// A ping of the AC and its answer.
static void ping() { feed(PING); runModule(); }
// The module run for ms milliseconds, one pass each; what it sends stays in `sent`.
static void silentFor(uint32_t ms) { for (uint32_t i = 0; i < ms; i++) runModule(1); }
// The same with a ping every 3 s, so that the link stays up.
static void pingFor(uint32_t ms) {
  for (uint32_t i = 0; i < ms; i++) {
    if (i % 3000 == 0) feed(PING);
    runModule(1);
  }
}
// Runs until a set frame is on the wire (at most 200 ms), and returns it; what else was sent is dropped.
static std::vector<uint8_t> untilSet() {
  for (int i = 0; i <= 200; i++) {
    for (size_t at = 0; at < sent.size(); at += 10 + sent[at + 6]) {
      if (sent[at + 2] == 0x06 && sent[at + 6] == 15) {
        const std::vector<uint8_t> f(sent.begin() + at, sent.begin() + at + 25);
        sent.clear();
        return f;
      }
    }
    runModule(1);
  }
  sent.clear();
  return {};
}

// Restart the module and let it decode one status, so that queued commands are judged against it.
static void restartWith(const char *status) {
  auxProtocol().end();
  auxProtocol().begin();
  feedCrc(status); runModule();
  sent.clear();
}
// A ping and a status in one pass, and the set frame built from the queued commands.
static std::vector<uint8_t> setOn(const char *status) {
  feed(PING);
  feedCrc(status);
  sent.clear();
  return untilSet();
}
static void expectSet(const char *status, const char *frame, const char *what) {
  expect(setOn(status) == withCrc(frame), what);
}

// A pass that comes packet_timeout_ms or more after a frame's start reads what waits before it gives the frame up:
// a rest that waited in the UART buffer completes it, a part that stays incomplete
// is given up, and a whole frame behind a truncated one is read.
static void testSlowPass() {
  const std::vector<uint8_t> f = withCrc(CAPTURED_ON);
  restartWith(CAPTURED_OFF);
  uint32_t frames = auxStats().rx_frames, timeouts = auxStats().rx_timeouts, junk = auxStats().rx_junk_bytes;
  fromAc.assign(f.begin(), f.begin() + 12);
  runModule();
  fromAc.assign(f.begin() + 12, f.end());
  fake_ms += cfg.packet_timeout_ms;
  runModule();
  expect(auxStats().rx_frames == frames + 1 && auxStats().rx_timeouts == timeouts &&
             auxStats().rx_junk_bytes == junk && auxState().power,
         "late pass: the waiting rest completes the frame");
  // The rest is only partly there: given up, and what was read is junk.
  fromAc.assign(f.begin(), f.begin() + 12);
  runModule();
  fromAc.assign(f.begin() + 12, f.begin() + 20);
  fake_ms += cfg.packet_timeout_ms;
  runModule();
  expect(auxStats().rx_frames == frames + 1 && auxStats().rx_timeouts == timeouts + 1 &&
             auxStats().rx_junk_bytes == junk + 8,
         "late pass: a frame still incomplete is given up");
  restartWith(CAPTURED_OFF);
  frames = auxStats().rx_frames;
  timeouts = auxStats().rx_timeouts;
  fromAc.assign(f.begin(), f.begin() + 12);
  runModule();
  fromAc = f;
  fake_ms += cfg.packet_timeout_ms;
  runModule();
  expect(auxStats().rx_frames == frames + 1 && auxStats().rx_timeouts == timeouts + 1 && auxState().power,
         "late pass: the whole frame behind the part is read");
  auxProtocol().end();
}

// Busy() from the queued command to the trailing status.
static void testBusy() {
  AcProtocol &p = auxProtocol();
  String err;
  restartWith(CAPTURED_ON);
  ping();
  feedCrc(CAPTURED_ON); runModule();
  expect(!p.busy() && p.failedKeys() == 0, "busy: a status poll is no command");
  ClimateCommand c;
  c.target = 22.0f;
  expect(p.apply(c, err) && p.busy(), "busy: queued");
  expect(untilSet().size() == 25 && p.busy(), "busy: the set frame is out");
  p.setPaused(true);
  expect(!p.busy() && p.failedKeys() == keyBit(AK_TARGET), "busy: dropped by the pause");
  p.setPaused(false);
  p.end();
}

// Take the queued commands up to the set frame on the wire; returns that frame.
static std::vector<uint8_t> toSet() { return setOn(CAPTURED_ON); }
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
  cfg.reply_timeout_ms = 800;
  ClimateCommand heat, warm, fanMode, swing;
  heat.mode = CL_HEAT;
  warm.target = 22.0f;
  fanMode.mode = CL_FAN;
  swing.swing = CS_BOTH;

  // No status to build on: the command is given up after 12000 ms, with the link up.
  auxProtocol().end();
  auxProtocol().begin();
  expect(p.apply(heat, err), "failed: queued");
  pingFor(11900);
  expect(p.busy() && p.failedKeys() == 0, "failed: still waiting for a status");
  pingFor(200);
  expect(!p.busy() && p.failedKeys() == keyBit(AK_MODE), "failed: no status came");
  expect(p.apply(heat, err) && p.failedKeys() == 0, "failed: a newer command clears it");
  p.setPaused(true);
  expect(p.failedKeys() == keyBit(AK_MODE), "failed: TCP bridge");
  p.setPaused(false);

  restartWith(CAPTURED_ON);
  ping();
  expect(p.apply(swing, err) && p.applyExtra("turbo", "on", err), "failed: swing and turbo");
  fake_ms += 10000;
  runModule();
  expect(p.failedKeys() == (keyBit(AK_SWING) | keyBit(AK_TURBO)), "failed: the pings stop; swing is one setting");

  restartWith(CAPTURED_ON);
  expect(p.apply(warm, err), "failed: set unanswered");
  toSet();
  silentFor(1500);
  expect(p.busy() && p.failedKeys() == 0, "failed: the set frame is still being tried");
  silentFor(1500);
  expect(!p.busy() && p.failedKeys() == keyBit(AK_TARGET), "failed: set frame unanswered");

  restartWith(CAPTURED_ON);
  expect(p.apply(warm, err), "failed: wrong CRC");
  ackSet(toSet(), false);
  expect(p.busy() && p.failedKeys() == 0, "failed: a wrong CRC does not acknowledge");
  silentFor(3000);
  expect(p.failedKeys() == keyBit(AK_TARGET), "failed: set frame answered with a wrong CRC");

  restartWith(CAPTURED_ON);
  expect(p.apply(warm, err), "failed: newer value");
  toSet();
  expect(p.apply(warm, err) && p.apply(heat, err), "failed: queued behind the set frame");
  silentFor(3000);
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
  ping();
  target.setpoint = 20;
  expect(!auxQueueCommand(target, err), "failed: a set point in fan mode is refused");
  // A set point taken while the unit was cooling, replayed on a unit that the remote has since set to fan only.
  restartWith(CAPTURED_ON);
  expect(p.apply(warm, err), "failed: set point taken");
  setOn("BB 00 07 00 00 00 0F 00 01 11 7F 12 8C 20 00 C2 00 00 20 00 10 00 05");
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
    silentFor(3000);
    expect(p.failedKeys() == keyBit(AK_FAN), "failed: a fan flag is named fan");
    restartWith(CAPTURED_ON);
    expect(p.apply(low, err), "failed: fan low queued");
    toSet();
    silentFor(3000);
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
    silentFor(3000);
    expect(p.failedKeys() == keyBit(AK_FAN), "failed: fan by field");
  }
  // A command of several fields (/api/cmd and MQTT): the other flag keeps its own name.
  {
    AcCommand c;
    expect(parseCommandField("fan", "turbo", c, err) && parseCommandField("mute", "off", c, err), "failed: two fields");
    restartWith(CAPTURED_ON);
    expect(auxQueueCommand(c, err), "failed: two fields queued");
    toSet();
    silentFor(3000);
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
    silentFor(3000);
    const ApiKey flag = std::string(b[1]) == "turbo" || std::string(b[3]) == "turbo" ? AK_TURBO : AK_MUTE;
    expect(p.failedKeys() == (keyBit(AK_FAN) | keyBit(flag)), "failed: the switch of the fan's flag is named too");
  }
  restartWith(CAPTURED_ON);
  expect(p.applyExtra("turbo", "on", err) && p.applyExtra("mute", "on", err), "failed: the switches");
  toSet();
  silentFor(3000);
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
  ackSet(untilSet(), true);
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
  expect(apiCapabilitiesJson(&p, {}).find("\"clean_command\":true") != std::string::npos, "clean_start offered");
  restartWith(CAPTURED_OFF);
  expect(!p.startSelfClean(err), "refused without a ping");
  ping();
  sent.clear();
  expect(p.startSelfClean(err), "queued while off");
  expect(p.selfCleanOutcome() == CSEND_PENDING, "pending until the set frame is on the wire");
  expectSet(CAPTURED_OFF, "BB 00 06 80 00 00 0F 00 00 01 7F 12 8C 20 00 22 00 00 04 00 10 00 05", "self clean set frame");
  expect(p.selfCleanOutcome() == CSEND_SENT, "sent");

  restartWith(CAPTURED_ON);
  ping();
  expect(!p.startSelfClean(err), "refused while on");

  restartWith(CAPTURED_OFF);
  ping();
  expect(p.startSelfClean(err), "queued while off, switched on before the set frame");
  expectSet(CAPTURED_ON, "BB 00 06 80 00 00 0F 00 00 01 7F 12 8C 20 00 22 00 00 20 00 10 00 05",
            "no clean bit for a running unit");
  expect(p.selfCleanOutcome() == CSEND_RUNNING, "dropped: unit running");

  // Clean, then power on, in one set frame: power without the clean bit (AUX_SPEC.md 4.4).
  ClimateCommand on;
  on.power = 1;
  restartWith(CAPTURED_OFF);
  ping();
  expect(p.startSelfClean(err) && p.apply(on, err), "queue clean, power on");
  expect(!auxPendingState().clean && auxPendingState().power, "pending state without the clean bit");
  expectSet(CAPTURED_OFF, "BB 00 06 80 00 00 0F 00 00 01 7F 12 8C 20 00 22 00 00 20 00 10 00 05", "clean then on");
  expect(p.selfCleanOutcome() == CSEND_REPLACED, "dropped by the power on: replaced, not running");

  // A unit that is cleaning (off, clean bit in its status) is switched on: the bit is not copied.
  static const char *CLEANING = "BB 00 07 00 00 00 0F 00 01 11 7F 12 8C 20 00 22 00 00 04 00 10 00 05";
  ClimateCommand cool;
  cool.mode = CL_COOL;
  restartWith(CLEANING);
  expect(p.apply(cool, err), "mode while cleaning");
  expectSet(CLEANING, "BB 00 06 80 00 00 0F 00 00 01 7F 12 8C 20 00 22 00 00 20 00 10 00 05", "no clean bit with on");

  // A TCP bridge client arrives before the frame is out: the clean is dropped and is not sent afterwards.
  restartWith(CAPTURED_OFF);
  ping();
  expect(p.applyExtra("vertical_louver", "3", err) && p.startSelfClean(err), "queue louver, clean");
  p.setPaused(true);
  expect(p.selfCleanOutcome() == CSEND_SILENCED, "dropped by the pause");
  p.setPaused(false);
  expect(auxPendingState().vlouver == auxState().vlouver, "the queued louver is dropped too");

  restartWith(CAPTURED_OFF);
  ping();
  expect(p.startSelfClean(err), "queue clean");
  p.setListenOnly(true);
  expect(p.selfCleanOutcome() == CSEND_SILENCED && !auxPendingState().clean, "dropped by listen only");
  p.setListenOnly(false);

  // The unit answers no query: the last status grows too old to build on.
  restartWith(CAPTURED_OFF);
  pingFor(12100);
  expect(!p.startSelfClean(err) && p.applyExtra("clean", "on", err), "queue clean on an old status: by its key only");
  pingFor(12100);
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

// In auto no set temperature is sent to an AUX unit.
static const char *AUTO_ON = "BB 00 07 00 00 00 0F 00 01 11 7F 12 8C 20 00 02 00 00 20 00 10 00 05";
static const char *AUTO_OFF = "BB 00 07 00 00 00 0F 00 01 11 7F 12 8C 20 00 02 00 00 00 00 10 00 05";
static const char *AUTO_TEXT = "no set temperature is sent in auto mode";
static const char *STORED_TEXT = "no set temperature while the stored mode is auto: name another mode";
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
  std::vector<uint8_t> f = setOn(AUTO_ON);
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
    f = setOn(CAPTURED_ON);
    expect(f.size() == 25 && (f[10] >> 3) + 8 == 22 && p.failedKeys() == 0, "cool, heat, dry: sent");
  }

  // Before the first status the mode is not known: the command is queued and judged on the status that is read.
  auxProtocol().end();
  auxProtocol().begin();
  sent.clear();
  expect(p.apply(warm, err), "no status yet: a temperature is queued");
  f = setOn(AUTO_ON);
  expect(f.size() == 25 && (f[10] >> 3) + 8 == 23, "no status yet, then auto: the frame keeps the unit's value");
  expect(p.failedKeys() == target && p.replacedKeys() == 0, "no status yet, then auto: target is named");
  auxProtocol().end();
  auxProtocol().begin();
  sent.clear();
  expect(!p.apply(autoWarm, err) && !strcmp(err.c_str(), AUTO_TEXT), "no status yet: a named auto mode is judged");

  // The remote turns the unit to auto between the command and the frame.
  restartWith(CAPTURED_ON);
  expect(p.apply(warm, err), "turned auto: taken in cool");
  f = setOn(AUTO_ON);
  expect(f.size() == 25 && (f[10] >> 3) + 8 == 23 && p.failedKeys() == target, "turned auto: target is named");

  // A later command of the same frame turns the mode.
  for (const ClimateCommand *later : {&autoMode, &fanMode}) {
    restartWith(CAPTURED_ON);
    expect(p.apply(coolWarm, err) && p.apply(*later, err), "mode after a temperature: taken");
    ackSet(setOn(CAPTURED_ON), true);
    expect(p.failedKeys() == target && p.replacedKeys() == target, "mode after a temperature: target is replaced");
  }
  restartWith(CAPTURED_ON);
  expect(p.apply(coolWarm, err) && p.apply(autoMode, err) && p.apply(coolMode, err), "auto and back to cool");
  f = setOn(CAPTURED_ON);
  expect(f.size() == 25 && (f[10] >> 3) + 8 == 22 && p.failedKeys() == 0, "auto and back to cool: nothing lost");

  // The restore after a self clean of a unit that ran in auto.
  restartWith(AUTO_ON);
  ping();
  RestoreSnap snap = {};
  expect(p.restoreSnapshot(snap) && snap.mode == CL_AUTO, "restore: snapshot in auto");
  restartWith(AUTO_OFF);
  expect(p.restoreApply(snap, err), "restore: an auto snapshot is accepted");
  f = setOn(AUTO_OFF);
  expect(f.size() == 25 && (f[15] & 0xE0) == MODE_AUTO && (f[18] & 0x20) && p.failedKeys() == 0,
         "restore: auto, on, and no set temperature");
  p.end();
}

// "Unit holds its own temperature in AUTO" switched off, a set temperature goes to the unit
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
    std::vector<uint8_t> f = setOn(status);
    expect(f.size() == 25 && (f[15] & 0xE0) == MODE_AUTO && (f[10] >> 3) + 8 == 22 && !(f[12] & 0x80) &&
               p.failedKeys() == 0,
           "setting off: it is in the frame");
  }

  restartWith(CAPTURED_ON);
  expect(p.apply(autoWarm, err), "setting off: auto and a temperature taken");
  std::vector<uint8_t> f = setOn(CAPTURED_ON);
  expect(f.size() == 25 && (f[15] & 0xE0) == MODE_AUTO && (f[10] >> 3) + 8 == 22, "setting off: both go out");

  restartWith(CAPTURED_ON);
  expect(p.apply(coolWarm, err) && p.apply(autoMode, err), "setting off: auto after a temperature");
  ackSet(setOn(CAPTURED_ON), true);
  expect(p.failedKeys() == 0 && p.replacedKeys() == 0, "setting off: the temperature is not replaced");

  restartWith(CAPTURED_ON);
  expect(p.apply(coolWarm, err) && p.apply(fanMode, err), "setting off: fan after a temperature");
  ackSet(setOn(CAPTURED_ON), true);
  expect(p.failedKeys() == keyBit(AK_TARGET) && p.replacedKeys() == keyBit(AK_TARGET),
         "setting off: fan mode still replaces it");
  restartWith(CAPTURED_ON);
  expect(p.apply(fanMode, err) && !p.apply(warm, err) && !strcmp(err.c_str(), "no set temperature in fan mode"),
         "setting off: fan mode still refuses one");

  // The restore of a unit that ran in auto carries the temperature of the snapshot, not the one the unit reads then.
  restartWith(AUTO_ON);
  ping();
  RestoreSnap snap = {};
  expect(p.restoreSnapshot(snap) && snap.mode == CL_AUTO, "setting off: snapshot in auto");
  static const char *AUTO_OFF_16 = "BB 00 07 00 00 00 0F 00 01 11 47 12 8C 20 00 02 00 00 00 00 10 00 05";
  restartWith(AUTO_OFF_16);
  expect(p.restoreApply(snap, err), "setting off: restore accepted");
  f = setOn(AUTO_OFF_16);
  expect(f.size() == 25 && (f[15] & 0xE0) == MODE_AUTO && (f[10] >> 3) + 8 == 23 && (f[12] & 0x80) &&
             p.failedKeys() == 0,
         "setting off: the restore carries 23.5");

  // Queued while off, switched on before the frame is built: judged then.
  restartWith(AUTO_ON);
  expect(p.apply(warm, err), "setting off: queued");
  autoSends(false);
  f = setOn(AUTO_ON);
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
  expectSet(CAPTURED_OFF, "BB 00 06 80 00 00 0F 00 00 01 7F 12 8C 20 00 22 00 00 20 00 10 00 05", "off then cool: on");

  ClimateCommand turbo, low, quiet;
  turbo.fan = CF_TURBO;
  low.fan = CF_LOW;
  quiet.fan = CF_QUIET;
  restartWith(CAPTURED_ON);
  expect(p.apply(turbo, err) && p.apply(low, err), "queue turbo, low");
  expectSet(CAPTURED_ON, "BB 00 06 80 00 00 0F 00 00 01 7F 12 8C 60 00 22 00 00 20 00 10 00 05", "turbo then low: low");

  restartWith(CAPTURED_ON);
  expect(p.apply(quiet, err) && p.apply(turbo, err), "queue quiet, turbo");
  expectSet(CAPTURED_ON, "BB 00 06 80 00 00 0F 00 00 01 7F 12 8C 20 40 22 00 00 20 00 10 00 05", "quiet then turbo");

  restartWith(CAPTURED_ON);
  expect(p.applyExtra("mute", "1", err) && p.applyExtra("turbo", "1", err), "queue mute, turbo extras");
  expectSet(CAPTURED_ON, "BB 00 06 80 00 00 0F 00 00 01 7F 12 8C 20 40 22 00 00 20 00 10 00 05", "mute then turbo");

  restartWith(CAPTURED_ON);
  expect(p.applyExtra("health", "1", err) && p.applyExtra("sleep", "1", err), "queue health, sleep extras");
  expectSet(CAPTURED_ON, "BB 00 06 80 00 00 0F 00 00 01 7F 12 8C 20 00 26 00 00 20 00 10 00 05", "health then sleep");

  restartWith(CAPTURED_OFF);
  expect(p.applyExtra("mildew", "1", err) && p.applyExtra("clean", "1", err), "queue mildew, clean extras");
  expectSet(CAPTURED_OFF, "BB 00 06 80 00 00 0F 00 00 01 7F 12 8C 20 00 22 00 00 04 00 10 00 05", "mildew then clean");

  restartWith(CAPTURED_ON);
  expect(p.applyExtra("health", "1", err) && p.apply(turbo, err), "queue health, turbo");
  expectSet(CAPTURED_ON, "BB 00 06 80 00 00 0F 00 00 01 7F 12 8C 20 40 22 00 00 22 00 10 00 05", "health and turbo");

  ClimateCommand dry, fanOnly;
  dry.mode = CL_DRY;
  fanOnly.mode = CL_FAN;
  restartWith(CAPTURED_ON);
  expect(p.apply(turbo, err) && p.apply(dry, err), "queue turbo, dry");
  expectSet(CAPTURED_ON, "BB 00 06 80 00 00 0F 00 00 01 7F 12 8C 20 00 42 00 00 20 00 10 00 05", "turbo then dry");

  restartWith(CAPTURED_ON);
  expect(p.applyExtra("sleep", "1", err) && p.apply(fanOnly, err), "queue sleep, fan only");
  expectSet(CAPTURED_ON, "BB 00 06 80 00 00 0F 00 00 01 7F 12 8C 20 00 C2 00 00 20 00 10 00 05", "sleep then fan");

  restartWith(CAPTURED_ON);
  expect(!p.applyExtra("clean", "1", err), "clean refused while on");
  expect(p.apply(off, err) && p.applyExtra("clean", "1", err), "off then clean accepted");
  expectSet(CAPTURED_ON, "BB 00 06 80 00 00 0F 00 00 01 7F 12 8C 20 00 22 00 00 04 00 10 00 05", "off then clean");

  restartWith(CAPTURED_ON);
  expect(p.apply(off, err), "queue off");
  expectSet(CAPTURED_ON, "BB 00 06 80 00 00 0F 00 00 01 7F 12 8C 20 00 22 00 00 00 00 10 00 05", "off");
  expect(p.applyExtra("clean", "1", err), "clean accepted while the sent off is unconfirmed");

  ClimateCommand swingOff;
  swingOff.swing = CS_OFF;
  restartWith(CAPTURED_ON);
  expect(p.applyExtra("vertical_louver", "3", err) && p.apply(swingOff, err), "queue louver 3, swing off");
  expectSet(CAPTURED_ON, "BB 00 06 80 00 00 0F 00 00 01 7B F2 8C 20 00 22 00 00 20 00 10 00 05", "louver kept");

  restartWith(CAPTURED_ON);
  bool accepted = true;
  for (int i = 0; i < 16; i++) accepted = accepted && p.apply(cool, err);
  expect(accepted && !p.apply(cool, err), "seventeenth queued command refused");
  expect(!strcmp(err.c_str(), "command queue full"), "the refusal says why");

  // Health queued while the unit was on; the status read before the set frame says off: health is left out.
  restartWith(CAPTURED_ON);
  expect(p.applyExtra("health", "1", err), "health accepted while on");
  expectSet(CAPTURED_OFF, "BB 00 06 80 00 00 0F 00 00 01 7F 12 8C 20 00 22 00 00 00 00 10 00 05", "no health while off");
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
  expectSet(CAPTURED_OFF, "BB 00 06 80 00 00 0F 00 00 01 7F 12 8C 20 00 22 00 00 20 00 10 00 05",
            "set frame for power on: power bit, mode as it was");

  restartWith(CAPTURED_ON);
  AcCommand celsius;
  celsius.fahrenheit = 0;
  expect(auxQueueCommand(celsius, err), "queue fahrenheit off");
  expectSet(CAPTURED_ON, "BB 00 06 80 00 00 0F 00 00 01 7F 12 8C 20 00 20 00 00 20 00 10 00 05",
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
  expect(std::vector<uint8_t>(probe, probe + n) == hx(Q20), "probe bytes");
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
    expect(!p.state().valid && p.state().mode == CL_COOL && p.state().target == 23.5f,
           "the short status is older than 12000 ms: not valid");
    fake_ms = at;
  }

  p.extrasJson(x);
  expect(x.s == "{\"turbo\":false,\"mute\":false,\"sleep\":false,\"health\":false,\"clean\":false,"
                "\"display\":true,\"mildew\":false,\"fahrenheit\":true,\"power_limit\":false,\"power_limit_value\":0,"
                "\"vertical_louver\":7,\"indoor_fan\":2}",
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
  ping();
  expect(sentIs(PING_REPLY), "ping reply");
  expect(p.linkUp(), "link up after a ping");
  expect(setOn(CAPTURED_ON) == withCrc("BB 00 06 80 00 00 0F 00 00 01 60 F2 0C 60 00 82 00 00 20 00 10 00 00"),
         "set frame for heat, 20 C, fan low, vertical swing");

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
  ping();
  expect(!p.applyExtra("power_limit_value", "50", err) && !strcmp(err.c_str(), "power limit only on inverter units"),
         "power limit value on inverter units only");

  // listen only: a ping is parsed and nothing is sent
  p.end();
  p.begin();
  p.setListenOnly(true);
  sent.clear();
  ping();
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
  ping();
  expect(sentIs(PING_REPLY), "only the ping reply after the pause");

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
  ping();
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
  ping();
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
  ping();
  sent.clear();
  RestoreSnap snap = {};
  expect(p.restoreSnapshot(snap) && snap.proto == PROTO_AUX && snap.mode == CL_COOL, "snapshot while on");
  expect(p.remoteMinutes() == 12, "IR minute counter: body byte 4 bits 0-5");
  expect(p.selfCleanRunning() == 0, "not cleaning");
  // Off, as the scheduler sends it: the captured settings without the power bit.
  restartWith(CAPTURED_ON);
  ping();
  sent.clear();
  ClimateCommand off;
  off.mode = CL_OFF;
  expect(p.apply(off, err), "off queued");
  expect(!auxPendingState().power, "off");
  expectSet(CAPTURED_ON, "BB 00 06 80 00 00 0F 00 00 01 7F 12 8C 20 00 22 00 00 00 00 10 00 05", "power off set frame");
  restartWith(CAPTURED_OFF);
  ping();
  sent.clear();
  RestoreSnap none = {};
  expect(!p.restoreSnapshot(none), "no snapshot of an off unit");
  expect(p.startSelfClean(err), "clean queued once off");
  expectSet(CAPTURED_OFF, "BB 00 06 80 00 00 0F 00 00 01 7F 12 8C 20 00 22 00 00 04 00 10 00 05", "clean bit, power off");
  expect(p.selfCleanOutcome() == CSEND_SENT, "sent");

  restartWith("BB 00 07 00 00 00 0F 00 01 11 7F 12 8C 20 00 22 00 00 04 00 10 00 05");
  ping();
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
    ping();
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

// Every place where one setting turns another off in the set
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
    ping();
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
  silentFor(3000);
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
  silentFor(3000);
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
      ping();
      sent.clear();
      pairGive(o, s, giveItem);
      if (!o.accepted) return o;
      sent = setOn(status.c_str());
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

// ---- The factory module's behaviour.
static const char *NET00_02 = "BB 00 0B 80 00 00 02 00 00 02 37 7D";
static const char *NET00_03 = "BB 00 0B 80 00 00 02 00 00 03 37 7C";
static const char *NET00_01 = "BB 00 0B 80 00 00 02 00 00 01 37 7E";
static const char *ASKS_09 = "BB 00 09 00 00 00 01 00 02 38 FF";
static const char *ANSWER_09 = "BB 00 09 80 01 00 00 00 3A 7F";
static const char *BIG_REPLY_20 =
    "BB 00 07 00 00 00 19 00 01 20 E0 39 00 02 54 36 36 36 36 64 28 28 2B 39 00 00 AB 2D 00 00 00 03 00";
static const char *REPORT_2C =
    "BB 00 07 00 00 00 19 00 01 2C E0 39 00 02 54 36 36 36 36 64 28 28 2B 39 00 00 AB 2D 00 00 00 03 00";
// The status the AC answers 10 01 with: CAPTURED_ON / CAPTURED_OFF with the code 10.
static const char *ON_10 = "BB 00 07 00 00 00 0F 00 01 10 7F 12 8C 20 00 22 00 00 20 00 10 00 05";
static const char *OFF_10 = "BB 00 07 00 00 00 0F 00 01 10 7F 12 8C 20 00 22 00 00 00 00 10 00 05";

struct Tx {
  uint32_t at;
  std::vector<uint8_t> f;
};
// The engine run for ms milliseconds, with a ping every `every` ms (0: none), the first at once. Returns every frame
// sent with its time since the start. With `ac`, each query is answered 10 ms later as the AC does.
static std::vector<Tx> trace(uint32_t ms, uint32_t every = 3000, const char *ac = nullptr) {
  std::vector<Tx> out;
  int answer = 0;
  uint32_t due = 0;
  sent.clear();
  for (uint32_t i = 0; i < ms; i++) {
    if (every && i % every == 0) feed(PING);
    if (answer && i >= due) {
      feedCrc(answer == 1 ? ac : BIG_REPLY_20);
      answer = 0;
    }
    auxLoop();
    for (size_t at = 0; at < sent.size();) {
      const size_t n = 10 + sent[at + 6];
      const std::vector<uint8_t> f(sent.begin() + at, sent.begin() + at + n);
      out.push_back({i, f});
      if (ac && (f == hx(Q10) || f == hx(Q20))) {
        answer = f == hx(Q10) ? 1 : 2;
        due = i + 10;
      }
      at += n;
    }
    sent.clear();
    fake_ms++;
  }
  return out;
}
static std::vector<uint32_t> times(const std::vector<Tx> &t, const char *h) {
  std::vector<uint32_t> v;
  for (const Tx &x : t)
    if (x.f == hx(h)) v.push_back(x.at);
  return v;
}
static size_t count(const std::vector<Tx> &t, const char *h) { return times(t, h).size(); }
static void newLink(bool net) {
  auxSetNetworkUp(false);
  auxSetPaused(false);
  auxSetListenOnly(false);
  auxBegin();
  auxSetNetworkUp(net);
  fromAc.clear();
  sent.clear();
}

// Ping answer, 20 01 / 10 01 cycle, retries, start-up, network status, type 09.
static void factoryFrames() {
  std::vector<Tx> t;
  // The ping answer: at once, for every ping, also two in one pass.
  newLink(false);
  feed(PING); run(1);
  expect(sentIs(PING_REPLY), "ping answer");
  feed(PING); feed(PING); run(1);
  expect(sentIs((std::string(PING_REPLY) + " " + PING_REPLY).c_str()), "two pings, two answers");

  // 20 01 every 4000 ms from the start, 10 01 after each 01 2x and none after a 01 1x; no ping needed.
  for (const char *status : {ON_10, OFF_10}) {
    for (uint32_t every : {3000u, 0u}) {
      newLink(false);
      t = trace(21000, every, status);
      const std::vector<uint32_t> big = times(t, Q20), small = times(t, Q10);
      bool period = big.size() == 5 && big[0] >= 4000 && big[0] <= 4090;
      for (size_t i = 1; period && i < big.size(); i++)
        period = big[i] - big[i - 1] >= 3920 && big[i] - big[i - 1] <= 4080;
      expect(period, "20 01 every 4000 ms, unit on and off, with and without pings");
      bool follows = small.size() == big.size();
      for (size_t i = 0; follows && i < small.size(); i++)
        follows = small[i] >= big[i] + 10 && small[i] <= big[i] + 90;
      expect(follows, "one 10 01 within a tick of each 01 20, none after 01 10");
      size_t others = 0;
      for (const Tx &x : t)
        if (x.f != hx(Q10) && x.f != hx(Q20) && x.f != hx(PING_REPLY)) others++;
      expect(others == 0, "nothing else is sent");
    }
  }
  // Also after the AC's own 01 2C report and after a set acknowledge with nothing outstanding.
  for (const char *frame : {REPORT_2C, "BB 00 07 00 00 00 04 00 01 01 00 00"}) {
    newLink(false);
    run(1);
    feedCrc(frame);
    t = trace(200, 0);
    expect(t.size() == 1 && t[0].f == hx(Q10), "10 01 after 01 2C and after 01 01");
  }

  // Unanswered: sent 3 times, 800 ms and a tick apart, then given up.
  newLink(false);
  const uint32_t timeouts = auxStats().poll_timeouts;
  t = trace(7900, 0);
  const std::vector<uint32_t> tries = times(t, Q20);
  expect(tries.size() == 3 && tries[1] - tries[0] >= 800 && tries[1] - tries[0] <= 880 && tries[2] - tries[1] >= 800 &&
             tries[2] - tries[1] <= 880 && auxStats().poll_timeouts == timeouts + 1,
         "3 sends, 800 ms apart, then dropped");
  // The settings are the two figures.
  cfg.poll_ms = 5000;
  cfg.reply_timeout_ms = 500;
  newLink(false);
  t = trace(9900, 0);
  const std::vector<uint32_t> own = times(t, Q20);
  expect(own.size() == 3 && own[0] >= 5000 && own[0] <= 5080 && own[1] - own[0] >= 500 && own[1] - own[0] <= 580,
         "poll_ms and reply_timeout_ms set the period and the reply timer");
  cfg.poll_ms = 4000;
  cfg.reply_timeout_ms = 800;

  // A reply of another sub does not take the head.
  newLink(false);
  trace(4100, 0);
  feedCrc(ON_10);  // answers 10 01, the head is 20 01
  t = trace(900, 0);
  expect(count(t, Q20) == 1, "a 01 1x does not remove a waiting 20 01");
  feedCrc(BIG_REPLY_20);
  t = trace(900, 0);
  expect(count(t, Q20) == 0 && count(t, Q10) == 2, "a 01 2x does, and 10 01 follows");

  // Network status: 00 02 then 00 03, each 3 times (no reply removes it), 00 01 on drop, nothing without a change.
  newLink(true);
  t = trace(5000, 0);
  bool order = t.size() >= 6;
  for (size_t i = 0; order && i < 6; i++) order = t[i].f == hx(i < 3 ? NET00_02 : NET00_03);
  expect(order && count(t, NET00_02) == 3 && count(t, NET00_03) == 3, "0B 00 02 and 00 03, three times each");
  t = trace(8000, 3000, ON_10);
  expect(count(t, NET00_02) == 0 && count(t, NET00_03) == 0, "nothing without a change");
  auxSetNetworkUp(false);
  t = trace(8000, 3000, ON_10);
  expect(count(t, NET00_01) == 3 && count(t, NET00_02) == 0, "0B 00 01 on the drop");
  auxSetNetworkUp(true);
  t = trace(8000, 3000, ON_10);
  expect(count(t, NET00_02) == 3 && count(t, NET00_03) == 3, "up again");
  newLink(false);
  t = trace(3000, 0);
  expect(t.empty(), "down from the start: nothing said");
  // Flapping fills the queue; nothing is lost for good: the state at the end is said.
  newLink(false);
  for (int i = 0; i < 40; i++) {
    auxSetNetworkUp(i % 2 == 0);
    run(1);
  }
  auxSetNetworkUp(true);
  t = trace(60000, 3000, ON_10);
  expect(!t.empty() && count(t, NET00_03) > 0, "after a flapping link");
  auxSetNetworkUp(true);
  t = trace(8000, 3000, ON_10);
  expect(count(t, NET00_03) == 0, "and then quiet");

  // Type 09 is answered; 0A is ignored.
  newLink(false);
  run(1);
  feed(ASKS_09); run(1);
  expect(sentIs(ANSWER_09), "09 answered");
  feedCrc("BB 00 0A 00 00 00 02 00 00 04"); run(2);
  expect(sent.empty(), "0A ignored");
  auxSetListenOnly(true);
  feed(ASKS_09); run(2);
  auxSetListenOnly(false);
  run(2);
  expect(sent.empty(), "09 not answered in listen only");

  // No 11 01, 21 01, 0A or C1 in a long trace with every AC frame fed.
  newLink(true);
  bool clean = true;
  int sets = 0;
  String err;
  const char *ALL[] = {ON_10, OFF_10, CAPTURED_ON, BIG_REPLY_20, REPORT_2C, "BB 00 07 00 00 00 04 00 01 01 00 00",
                       "BB 00 07 00 00 00 02 00 01 02", "BB 00 0A 00 00 00 02 00 00 04",
                       "BB 00 09 00 00 00 01 00 02", "BB 00 02 00 00 00 00 00"};
  for (int round = 0; round < 60; round++) {
    if (round % 10 == 5) auxQueueCommand(AcCommand(), err);
    feedCrc(ALL[round % 10]);
    for (const Tx &x : trace(500, 500)) {
      const uint8_t type = x.f[2];
      if (type == 0x0A || (type == 0x06 && x.f[6] == 2 && x.f != hx(Q10) && x.f != hx(Q20))) clean = false;
      if (type == 0x06 && x.f[6] == 5) clean = false;
      if (type == 0x06 && x.f[6] == 15) {
        sets++;
        if (x.f[8] != 0x00 || x.f[9] != 0x01) clean = false;
      }
    }
  }
  expect(clean && sets > 0, "no 11 01, 21 01, 0A or C1; set bodies start 00 01");
}

// The set command in the queue, its acknowledge and what drops it.
static void factoryCommands() {
  std::vector<Tx> t;
  AcCommand none;
  String err;
  auto isSet = [](const Tx &x) { return x.f[2] == 0x06 && x.f[6] == 15; };
  auto ack = [](const std::vector<uint8_t> &f) {
    char h[60];
    snprintf(h, sizeof(h), "BB 00 07 00 00 00 04 00 01 01 %02X %02X", f[23], f[24]);
    feedCrc(h);
  };
  // A query already queued or in flight is sent before the set: nothing is purged.
  newLink(false);
  run(1);
  feed(PING); feedCrc(CAPTURED_ON); run(1);
  trace(4100, 0);  // 20 01 is in flight
  feed(PING); run(1);
  expect(auxQueueCommand(none, err), "a command");
  t = trace(100, 0);
  expect(t.empty(), "the set waits out the reply timer of the query ahead");
  feedCrc(BIG_REPLY_20);
  t = trace(100, 0);
  expect(t.size() == 1 && isSet(t[0]), "then the set, ahead of the 10 01 that followed the reply");
  const std::vector<uint8_t> set = t.empty() ? std::vector<uint8_t>(25) : t[0].f;
  // A command queued while the set is out goes in the next one.
  AcCommand heat;
  heat.mode = MODE_HEAT;
  expect(auxQueueCommand(heat, err) && auxBusy(), "queued behind it");
  t = trace(300, 0);
  expect(t.empty(), "it waits");
  const uint32_t ok = auxStats().cmd_ok;
  ack(set);
  t = trace(100, 0);
  expect(t.size() == 1 && t[0].f == hx(Q10), "10 01 after the acknowledge");
  feedCrc(ON_10);
  t = trace(200, 0);
  expect(auxStats().cmd_ok == ok + 1, "confirmed by the 01 10");
  expect(t.size() == 1 && t[0].f == hx(Q10), "the second 10 01 is ahead of the next set");
  feedCrc(ON_10);
  t = trace(200, 0);
  expect(t.size() == 1 && isSet(t[0]) && (t[0].f[15] & 0xE0) == MODE_HEAT, "the next set holds the waiting command");

  // Acknowledged, but no 10 01 is answered: the command ends as failed.
  if (!t.empty()) ack(t[0].f);
  const uint32_t lost = auxStats().cmd_failed;
  t = trace(3000, 1000);
  expect(count(t, Q10) == 4 && !auxBusy() && auxStats().cmd_failed == lost + 1,
         "10 01 unanswered: failed, and the status is asked for anew");

  // The link expires with a set waiting behind a 0B: it is not sent later.
  newLink(true);
  feed(PING); feedCrc(CAPTURED_ON); run(1);
  expect(auxQueueCommand(none, err), "a command behind the network status");
  run(2);
  fake_ms += 10000;
  t = trace(12000, 3000, ON_10);
  expect(std::none_of(t.begin(), t.end(), isSet) && !auxBusy(), "the dropped set is not sent");
  // The same for the pause, listen only and the engine stopped.
  for (int how = 0; how < 3; how++) {
    newLink(true);
    feed(PING); feedCrc(CAPTURED_ON); run(1);
    expect(auxQueueCommand(none, err), "a command");
    run(2);
    if (how == 0) { auxSetPaused(true); t = trace(5000); expect(t.empty(), "paused: nothing"); auxSetPaused(false); }
    if (how == 1) { auxSetListenOnly(true); t = trace(5000); expect(t.empty(), "listen only: nothing"); auxSetListenOnly(false); }
    if (how == 2) { auxStop(); t = trace(5000); expect(t.size() == 0, "stopped: nothing"); auxBegin(); }
    sent.clear();
    t = trace(12000, 3000, ON_10);
    expect(std::none_of(t.begin(), t.end(), isSet) && !auxBusy(), "dropped, not sent afterwards");
    const std::vector<uint32_t> big = times(t, Q20);
    expect(!big.empty() && big[0] >= 3999, "the queries start again 4000 ms later");
  }

  // The link expired: the queries go on.
  newLink(false);
  trace(3000, 1000, ON_10);
  t = trace(20000, 0, ON_10);
  expect(count(t, Q20) == 5 && count(t, Q10) == 5, "queries without pings");

  // A status from before a pause is not built on.
  newLink(false);
  feed(PING); feedCrc(CAPTURED_ON); run(1);
  auxSetPaused(true);
  auxSetPaused(false);
  feed(PING); run(1);
  expect(auxQueueCommand(none, err), "a command after the pause");
  t = trace(500);
  expect(std::none_of(t.begin(), t.end(), isSet), "waits for a new status");
  feedCrc(ON_10);
  t = trace(200);
  expect(std::any_of(t.begin(), t.end(), isSet), "then goes");

  // 12000 ms of freshness.
  newLink(false);
  feedCrc(CAPTURED_ON); run(1);
  const uint32_t at = auxState().small_ms;
  fake_ms = at + 12000;
  expect(auxStatusFresh(), "12000 ms old: fresh");
  fake_ms = at + 12001;
  expect(!auxStatusFresh(), "older: not");
  run(1);
  fake_ms = at + 5;  // the same value after millis() wrapped
  expect(!auxStatusFresh(), "stays so across the wrap");
  cfg.poll_ms = 7000;
  feedCrc(CAPTURED_ON); run(1);
  fake_ms = auxState().small_ms + 21000;
  expect(auxStatusFresh(), "a poll of 7000 ms: three periods");
  cfg.poll_ms = 4000;

  // A raw frame is sent once when nothing is in flight.
  newLink(false);
  run(1);
  const uint8_t probe[2] = {0x30, 0x01};
  expect(auxSendRaw(probe, 2, 0x06), "a raw frame");
  t = trace(3000, 0);
  expect(t.size() == 1 && t[0].f == withCrc("BB 00 06 80 00 00 02 00 30 01"), "sent once");
}

// Edge cases: a wrong acknowledge (8), the 12000 ms limit of an acknowledged set (9), a status too old to
// build on (Blocking 2), and the ping answer's setting.
// Runs for at most ms milliseconds, answering each query, until a set frame is on the wire; returns it.
static std::vector<uint8_t> answeredUntilSet(uint32_t ms) {
  for (uint32_t i = 0; i < ms; i++) {
    if (i % 3000 == 0) feed(PING);
    auxLoop();
    fake_ms++;
    for (size_t at = 0; at < sent.size(); at += 10 + sent[at + 6]) {
      const std::vector<uint8_t> f(sent.begin() + at, sent.begin() + at + 10 + sent[at + 6]);
      if (f.size() == 25 && f[2] == 0x06) {
        sent.clear();
        return f;
      }
      if (f == hx(Q10)) feedCrc(ON_10);
      if (f == hx(Q20)) feedCrc(BIG_REPLY_20);
    }
    sent.clear();
  }
  return {};
}
static void feedAck(const std::vector<uint8_t> &f) {
  if (f.size() != 25) return;
  char h[60];
  snprintf(h, sizeof(h), "BB 00 07 00 00 00 04 00 01 01 %02X %02X", f[23], f[24]);
  feedCrc(h);
}

static void reviewFindings() {
  AcProtocol &p = auxProtocol();
  std::vector<Tx> t;
  AcCommand none, heat, cool;
  heat.mode = MODE_HEAT;
  cool.mode = MODE_COOL;
  String err;
  auto isSet = [](const Tx &x) { return x.f[2] == 0x06 && x.f[6] == 15; };
  auto noSet = [&](const std::vector<Tx> &v) { return std::none_of(v.begin(), v.end(), isSet); };

  // 3: forty changes of the network, fast and slower than a tick, do not hold a command back.
  for (uint32_t gap : {1u, 200u, 1000u}) {
    newLink(false);
    feed(PING); feedCrc(CAPTURED_ON); run(1);
    for (int i = 0; i < 40; i++) {
      auxSetNetworkUp(i % 2 == 0);
      trace(gap, 500, ON_10);
    }
    const uint32_t ok = auxStats().cmd_ok;
    expect(auxQueueCommand(heat, err), "flapping: a command");
    const std::vector<uint8_t> f = answeredUntilSet(10000);
    expect(f.size() == 25, "flapping: the set is on the wire within 10 s");
    feedAck(f);
    trace(1000, 500, ON_10);
    expect(auxStats().cmd_ok == ok + 1 && !auxBusy(), "flapping: the command ends ok");
    auxSetNetworkUp(true);
    trace(8000, 3000, ON_10);
    t = trace(8000, 3000, ON_10);
    expect(count(t, NET00_03) == 0 && count(t, NET00_02) == 0, "flapping: then quiet");
  }
  // The state at the end of a burst is the one said.
  newLink(false);
  run(1);
  for (int i = 0; i < 41; i++) { auxSetNetworkUp(i % 2 == 0); run(1); }
  t = trace(12000, 3000, ON_10);
  expect(count(t, NET00_03) == 3 && count(t, NET00_01) <= 3, "flapping: up is said at the end");

  // 4: after each way a command fails, the next set waits for a new status and carries its values.
  for (int how = 0; how < 3; how++) {
    newLink(false);
    feed(PING); feedCrc(CAPTURED_ON); run(1);
    expect(auxQueueCommand(heat, err), "after failure: the first command");
    t = trace(100, 0);
    expect(t.size() == 1 && isSet(t[0]), "after failure: its set");
    const std::vector<uint8_t> first = t.empty() ? std::vector<uint8_t>(25) : t[0].f;
    const uint32_t lost = auxStats().cmd_failed;
    // how 0: never acknowledged. how 1: acknowledged, no 10 01 answered. how 2: acknowledged, the 10 01 still being
    // tried at the 12000 ms limit (a long reply timer, and a long poll_ms so that no 20 01 piles up behind it).
    if (how == 2) { cfg.reply_timeout_ms = 5000; cfg.poll_ms = 30000; }
    if (how > 0) feedAck(first);
    for (int i = 0; i < 13000 && auxStats().cmd_failed == lost; i++) trace(1, i % 1000 ? 0 : 1);
    cfg.reply_timeout_ms = 800;
    cfg.poll_ms = 4000;
    expect(auxStats().cmd_failed == lost + 1, "after failure: the first one failed");
    expect(auxQueueCommand(none, err), "after failure: another command");
    t = trace(1000, 1000);
    expect(noSet(t) && auxBusy(), "after failure: no set from the old status");
    expect(count(t, Q10) >= 1, "after failure: the status is asked for");
    feed(PING);
    feedCrc(OFF_10);
    t = trace(8000, 1000);
    const auto set = std::find_if(t.begin(), t.end(), isSet);
    expect(set != t.end() && !(set->f[18] & 0x20) && (set->f[15] & 0xE0) == MODE_COOL,
           "after failure: the next set holds the values of the new status");
  }

  // 5: a wait that was running when sending stopped does not count against a command queued afterwards.
  newLink(false);
  feed(PING); run(1);
  expect(auxQueueCommand(heat, err), "old wait: a command without a status");
  run(2);
  auxSetPaused(true);
  trace(20000, 0);
  auxSetPaused(false);
  expect(auxQueueCommand(cool, err), "old wait: a command after the pause");
  feed(PING); run(2);
  expect(auxBusy(), "old wait: the new command still waits");
  feedCrc(ON_10);
  t = trace(200, 0);
  expect(std::any_of(t.begin(), t.end(), isSet), "old wait: and goes");

  // 6 and 7: the big status has the small one's floor, and stays old across the millis() wrap.
  newLink(false);
  cfg.poll_ms = 1000;
  feedCrc(BIG_REPLY_20); run(1);
  const uint32_t at = auxState().big_ms;
  fake_ms = at + 12000;
  run(1);
  expect(auxBigFresh(auxState(), at + 12000, cfg.poll_ms), "big status: 12000 ms with a short poll_ms");
  fake_ms = at + 12001;
  expect(!auxBigFresh(auxState(), fake_ms, cfg.poll_ms), "big status: older is not current");
  run(1);
  fake_ms = at + 5;  // the same value after millis() wrapped
  expect(!auxBigFresh(auxState(), fake_ms, cfg.poll_ms) && !p.state().errorKnown && std::isnan(p.state().room),
         "big status: stays old across the wrap");
  feedCrc(BIG_REPLY_20); run(1);
  expect(auxBigFresh(auxState(), fake_ms, cfg.poll_ms) && p.state().errorKnown, "big status: a new one is current");
  cfg.poll_ms = 4000;

  // 8: self clean and the remote's minutes are not read from an old status.
  restartWith(CAPTURED_OFF);
  ping();
  expect(p.selfCleanRunning() == 0 && p.remoteMinutes() >= 0, "fresh status: self clean and minutes read");
  pingFor(12100);
  err = "";
  expect(p.linkUp() && p.selfCleanRunning() == -1 && p.remoteMinutes() == -1, "old status: neither is read");
  expect(!p.startSelfClean(err) && !strcmp(err.c_str(), "no status from the unit") && !p.busy(),
         "old status: no clean started");
  p.end();

  // 10: a command with 14 frames queued waits for a place, and takes what is queued meanwhile with it.
  newLink(false);
  feed(PING); feedCrc(CAPTURED_ON); run(1);
  for (int i = 0; i < 14; i++) { feedCrc(BIG_REPLY_20); run(1); }  // each queues a 10 01
  expect(auxQueueCommand(heat, err), "full queue: a command");
  run(2);
  AcCommand sleep;
  sleep.sleep = 1;
  expect(auxQueueCommand(sleep, err), "full queue: a second one while the first waits");
  sent.clear();
  const std::vector<uint8_t> f = answeredUntilSet(10000);
  expect(f.size() == 25 && (f[15] & 0xE0) == MODE_HEAT && (f[15] & 0x04), "full queue: then both go in one set");
  feedAck(f);
  trace(1000, 500, ON_10);
  expect(!auxBusy(), "full queue: and ends");

  // 10: reply_timeout_ms 580, a 01 20 that takes 1500 ms: the command still ends ok.
  cfg.reply_timeout_ms = 580;
  newLink(false);
  feed(PING); feedCrc(CAPTURED_ON); run(1);
  trace(4050, 1000);  // 20 01 is out
  const uint32_t ok = auxStats().cmd_ok, timeouts = auxStats().poll_timeouts;
  expect(auxQueueCommand(heat, err), "slow reply: a command");
  t = trace(1450, 1000);
  expect(noSet(t), "slow reply: the set waits behind the query");
  feedCrc(BIG_REPLY_20);
  const std::vector<uint8_t> late = answeredUntilSet(1000);
  feedAck(late);
  trace(1000, 500, ON_10);
  expect(late.size() == 25 && auxStats().cmd_ok == ok + 1 && auxStats().poll_timeouts == timeouts && !auxBusy(),
         "slow reply: one command, ends ok");
  cfg.reply_timeout_ms = 800;
  newLink(false);
}

static void factoryLimits() {
  AcProtocol &p = auxProtocol();
  std::vector<Tx> t;
  AcCommand none;
  String err;
  auto isSet = [](const Tx &x) { return x.f[2] == 0x06 && x.f[6] == 15; };
  hideQueries = false;
  newLink(false);
  feed(PING); feedCrc(CAPTURED_ON); run(1);
  expect(auxQueueCommand(none, err), "a command");
  t = trace(100, 0);
  expect(t.size() == 1 && isSet(t[0]), "its set");
  feedCrc("BB 00 07 00 00 00 04 00 01 01 00 00");
  t = trace(2700, 0);
  expect(std::count_if(t.begin(), t.end(), isSet) == 2 && count(t, Q10) >= 1 && auxFailedKeys() == 0,
         "wrong CRC: the set is sent 3 times in all, and 10 01 is queued");

  // A 10 01 still being tried after 12000 ms (a long reply timer): the acknowledged command is given up then.
  cfg.reply_timeout_ms = 5000;
  newLink(false);
  feed(PING); feedCrc(CAPTURED_ON); run(1);
  expect(auxQueueCommand(none, err), "a command");
  t = trace(100, 0);
  const std::vector<uint8_t> set = t.empty() ? std::vector<uint8_t>(25) : t[0].f;
  char h[60];
  snprintf(h, sizeof(h), "BB 00 07 00 00 00 04 00 01 01 %02X %02X", set[23], set[24]);
  feedCrc(h);
  const uint32_t lost = auxStats().cmd_failed;
  trace(11900, 1000);
  expect(auxBusy() && auxStats().cmd_failed == lost, "acknowledged, waiting for its status");
  trace(200, 1000);
  expect(!auxBusy() && auxStats().cmd_failed == lost + 1, "given up after 12000 ms");
  cfg.reply_timeout_ms = 800;

  cfg.ping_reply = 0;
  newLink(false);
  feed(PING); run(1);
  expect(sent.empty(), "ping reply off");
  cfg.ping_reply = 1;

  // The unit answers nothing for 12 s: its old "on" is not the state, is not saved for a restore and is not built on.
  restartWith(CAPTURED_ON);
  ping();
  pingFor(12100);
  RestoreSnap snap = {};
  expect(!p.state().valid && p.linkUp() && !p.restoreSnapshot(snap), "old status: not valid, no snapshot");
  sent.clear();
  ClimateCommand warm;
  warm.target = 22.0f;
  expect(p.apply(warm, err), "a temperature is queued");
  pingFor(1000);
  bool sentSet = false;
  for (size_t at = 0; at < sent.size(); at += 10 + sent[at + 6]) sentSet = sentSet || sent[at + 6] == 15;
  expect(!sentSet && p.busy(), "no set frame from the old status");
  // The remote had switched it off. The set waits behind the unanswered query of that time.
  sent.clear();
  feedCrc(CAPTURED_OFF);
  pingFor(3000);
  std::vector<uint8_t> f;
  for (size_t at = 0; at < sent.size(); at += 10 + sent[at + 6])
    if (f.empty() && sent[at + 6] == 15) f.assign(sent.begin() + at, sent.begin() + at + 25);
  expect(f.size() == 25 && !(f[18] & 0x20), "built on the new status: the unit stays off");
  p.end();
}

// A set frame carries only what the command names: the factory module's side effects of a mode change are not applied.
static void onlyNamedChanges() {
  AcProtocol &p = auxProtocol();
  // Cool, fan auto, turbo, mute, sleep and health on.
  const char *ALL_ON = "BB 00 07 00 00 00 0F 00 01 10 7F 12 8C A0 C0 26 00 00 22 00 10 00 05";
  String err;
  ClimateCommand heat, fan, off;
  heat.mode = CL_HEAT;
  fan.mode = CL_FAN;
  off.mode = CL_OFF;
  restartWith(ALL_ON);
  expect(p.apply(off, err), "off");
  std::vector<uint8_t> f = setOn(ALL_ON);
  expect(f.size() == 25 && f[13] == 0xA0 && f[14] == 0xC0 && f[15] == 0x26 && f[18] == 0x02,
         "off leaves sleep, health, turbo, mute and the fan");
  restartWith(ALL_ON);
  expect(p.apply(heat, err), "another mode");
  f = setOn(ALL_ON);
  expect(f.size() == 25 && f[13] == 0xA0 && f[14] == 0xC0 && f[15] == 0x86, "heat leaves sleep, turbo, mute and the fan");
  restartWith(ALL_ON);
  expect(p.apply(fan, err), "fan mode");
  f = setOn(ALL_ON);
  expect(f.size() == 25 && f[13] == 0xA0 && f[14] == 0xC0 && f[15] == 0xC2, "fan mode clears sleep only, fan stays auto");
  p.end();
}

static void testFactory() {
  hideQueries = false;
  factoryFrames();
  factoryCommands();
  // The same across the millis() wrap: the 80, 800 and 4000 ms timers.
  for (uint32_t start : {0xFFFFF000u, 0xFFFFFFC0u, 0xFFFFE000u}) {
    fake_ms = start;
    newLink(false);
    std::vector<Tx> t = trace(16500, 3000, ON_10);
    expect(count(t, Q20) == 4 && count(t, Q10) == 4, "wrap: the cycle");
    fake_ms = start;
    newLink(false);
    t = trace(7900, 0);
    expect(count(t, Q20) == 3, "wrap: the three sends");
  }
  auxStop();
  std::vector<Tx> t = trace(5000);
  expect(t.empty(), "nothing when stopped");
  auxSetNetworkUp(false);
  factoryLimits();
  reviewFindings();
  hideQueries = true;
  onlyNamedChanges();
}

// The state document as climateJson() builds it (src/apiv1.cpp), parsed back whole: the members before "extras", which
// is the last one, and the extras object.
static std::vector<JsonField> stateExtras(AcProtocol &p, std::string &json) {
  String x;
  p.extrasJson(x);
  json = apiClimateJson(p.name(), p.linkUp(), &p.state(), x.c_str(), 65535, 0);
  std::vector<JsonField> outer, extras;
  std::string err;
  const size_t at = json.find(",\"extras\":");
  const bool whole = at != std::string::npos && json.size() > at + 11 && json.back() == '}' &&
                     apiParseObject((json.substr(0, at) + "}").c_str(), outer, err, SIZE_MAX) &&
                     apiParseObject(json.substr(at + 10, json.size() - at - 11).c_str(), extras, err, SIZE_MAX);
  expect(whole && !outer.empty(), "indoor_fan: the whole state document parses");
  return extras;
}

static const JsonField *field(const std::vector<JsonField> &v, const char *key) {
  for (const JsonField &f : v)
    if (f.key == key) return &f;
  return nullptr;
}

// The AUX extra "indoor_fan": the big status' b[5] & 0x07 as a number while that status is current, read-only.
static void testIndoorFan() {
  AcProtocol &p = auxProtocol();
  newLink(false);
  p.begin();
  // Every switch off, a three-digit power limit, louver 7: the longest form.
  const char *longest = "BB 00 07 00 00 00 0F 00 01 11 7F 12 8C 20 00 20 00 00 20 00 00 64 05";
  feedCrc(longest); runModule();
  std::string json;
  std::vector<JsonField> x = stateExtras(p, json);
  expect(!x.empty() && !field(x, "indoor_fan"), "indoor_fan: left out before a big status");

  std::string big = BIG_REPLY_20;
  const size_t b5 = 8 * 3 + 5 * 3;  // body byte 5 in the frame text
  for (int speed : {0, 7}) {
    big.replace(b5, 2, speed ? "07" : "00");
    feedCrc(longest); feedCrc(big.c_str()); runModule();
    x = stateExtras(p, json);
    const JsonField *f = field(x, "indoor_fan");
    expect(f && f->type == J_NUMBER && f->value == std::to_string(speed), "indoor_fan: a number in the state");
    String e;
    p.extrasJson(e);
    const std::string want =
        "{\"turbo\":false,\"mute\":false,\"sleep\":false,\"health\":false,\"clean\":false,\"display\":false,"
        "\"mildew\":false,\"fahrenheit\":false,\"power_limit\":false,\"power_limit_value\":100,\"vertical_louver\":7,"
        "\"indoor_fan\":" + std::to_string(speed) + "}";
    expect(std::string(e.c_str()) == want, "indoor_fan: the longest extras, whole");
    // extrasJson() formats into 256 bytes, the closing NUL included.
    if (speed == 7) printf("aux extras: longest %zu characters, %zu to spare\n", want.size(), 255 - want.size());
    expect(want.size() == 200, "indoor_fan: room left in the formatter");
  }

  expect(p.extraReadOnly("indoor_fan") && !p.extraReadOnly("turbo") && !p.extraReadOnly("vertical_louver"),
         "indoor_fan: a reading");
  ExtraInfo info;
  expect(!p.extraInfo("indoor_fan", info), "indoor_fan: not described");
  x = stateExtras(p, json);
  expect(apiCapabilitiesJson(&p, x).find("{\"key\":\"indoor_fan\",\"type\":\"number\",\"writable\":false}") !=
             std::string::npos,
         "indoor_fan: capabilities list it as not writable");
  std::vector<JsonField> in;
  std::string err;
  ApiCommand c;
  expect(apiParseObject("{\"indoor_fan\":2}", in, err) && !apiParseCommand(in, p, x, CL_COOL, c, err) &&
             err == "read-only key indoor_fan",
         "indoor_fan: an API command is refused");
  String refused;
  expect(!p.applyExtra("indoor_fan", "2", refused) && !strcmp(refused.c_str(), "unknown key") && !p.busy(),
         "indoor_fan: the module refuses it");

  fake_ms = auxState().big_ms + auxStatusMaxAge(cfg.poll_ms);
  x = stateExtras(p, json);
  expect(field(x, "indoor_fan"), "indoor_fan: still current at the age limit");
  fake_ms++;
  x = stateExtras(p, json);
  expect(!x.empty() && !field(x, "indoor_fan") && json.find("indoor_fan") == std::string::npos,
         "indoor_fan: an old big status leaves it out");
  expect(apiParseObject("{\"indoor_fan\":2}", in, err) && !apiParseCommand(in, p, x, CL_COOL, c, err),
         "indoor_fan: refused while left out too");
  p.end();
}

int main() {
  // config defaults that the engine reads (values from src/config.cpp configDefaults)
  memset(&cfg, 0, sizeof(cfg));
  cfg.aux_enabled = 1; cfg.ping_reply = 1; cfg.poll_ms = 4000; cfg.reply_timeout_ms = 800;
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
  // 2. nothing is sent before the first query is due, 4000 ms after sending became possible
  hideQueries = false;
  run(1);
  fake_ms += 3900;
  run(1);
  expect(sent.empty(), "silent until the first 20 01 is due");

  // 3. AC ping -> exact ping reply, no ping needed for the query
  feed(PING); run(1);
  expect(sentIs(PING_REPLY), "ping reply");
  fake_ms += 100;
  run(1);
  expect(sentIs(Q20), "20 01");

  // 4. its reply (captured big status, code 20) -> 10 01; then the small status (README example, code 10)
  feedCrc("BB 00 07 00 00 00 19 00 01 20 E0 39 00 02 54 36 36 36 36 64 28 28 2B 39 00 00 AB 2D 00 00 00 03 00");
  run(1);
  fake_ms += 80;
  run(1);
  expect(sentIs(Q10), "10 01 after the big status");
  static const char *README_STATUS = "BB 00 07 00 00 00 0F 00 01 10 97 00 02 60 00 20 00 00 00 00 00 00 00";
  feedCrc(README_STATUS);
  run(2);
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
  fake_ms += 80;
  run(1);
  expect(sentIs(Q10), "10 01 after 01 21 too");
  feedCrc(README_STATUS);
  run(1);

  // 6. command with no changes: the README set-params body with body[0] = 00; the ack echoes its CRC
  AcCommand none; String err;
  feed(PING);
  expect(auxQueueCommand(none, err), "queue command");
  run(1);
  fake_ms += 80;
  run(1);
  const std::vector<uint8_t> set = withCrc("BB 00 06 80 00 00 0F 00 00 01 97 00 02 60 00 20 00 00 00 00 00 00 00");
  expect(set[23] == 0x95 && set[24] == 0xFD, "its CRC");
  expect(sent.size() >= 12 && std::vector<uint8_t>(sent.end() - 25, sent.end()) == set, "set frame = README body");
  sent.clear();
  feedCrc("BB 00 07 00 00 00 04 00 01 01 95 FD");
  run(1);
  fake_ms += 80;
  run(1);
  expect(sentIs(Q10), "command step 3: 10 01 after the ack");

  // 7. setpoint 24.5 + power on + fan high: encoding per AUX_SPEC.md 4.3
  {
    feedCrc(README_STATUS);
    run(2);
    expect(auxStats().cmd_ok == 1, "first command completed");
    AcCommand c2; c2.setpoint = 24.5f; c2.power = 1; c2.fan = FAN_HIGH;
    expect(auxQueueCommand(c2, err), "queue command 2");
    run(1);
    fake_ms += 80;
    run(1);
    // byte10: (0x97&7)|((24-8)<<3)=0x87; byte12: 0x02|0x80=0x82; byte13: 0x20 (high); byte18: 0x20 (power); byte22: 5
    expect(sent == withCrc("BB 00 06 80 00 00 0F 00 00 01 87 00 82 20 00 20 00 00 20 00 00 00 05"),
           "set frame for 24.5 C, power on, fan high");
    sent.clear();
  }
  hideQueries = true;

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
  testFactory();
  testIndoorFan();

  printf("%d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
