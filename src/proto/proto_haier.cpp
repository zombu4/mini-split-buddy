// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// proto_haier.cpp - link driver of the Haier UART protocol. The dongle speaks first: it asks for the device version
// (hOn: then the device id), polls the status every 5 s, sends set and power frames and confirms the unit's alarm
// reports (hOn). A smartAir2 alarm report is read for its unit codes and not confirmed. The behaviour follows two sources, cited as file:line:
//   HP    paveldn/HaierProtocol (MIT license), below src/:  protocol/haier_protocol.cpp (timeouts, retries),
//         transport/protocol_transport.cpp (partial frame timeout)
//   ESPH  ESPHome's haier component:  haier_base.cpp, smartair2_climate.cpp, hon_climate.cpp (sequences, timings)
//   HAIS  enapt/haismart-local: PROTOCOL.md and packages/haismart-hrdp/src/haismart_hrdp/uss.py (alarm report bits)
// Not taken over from ESPH: WiFi signal reports, the alarm status poll, and the switch-off after a self clean
// (hon_climate.cpp:1213-1220): the dongle never switches a unit off on its own.
// Self clean is hOn only and uses the group-parameters frame (hon_climate.cpp:1586-1602), not the single parameter
// 5D 0D (:1603-1609): the group method is the source's default (climate.py:202-205) and the one this module sets
// settings with.
#include "proto_haier.h"
#include <new>
#ifdef ARDUINO_ARCH_ESP8266
#include "../hal/esp8266/tls_budget.h"
#endif
#include "haier_frame.h"
#include "../acuart.h"
#include "../bridge.h"
#include "../config.h"
#include <cmath>
#include <initializer_list>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

namespace {

const char NAME[] = "Haier";
bool beeperSetting = false;  // kept while the module does not exist, as across begin()

const uint32_t ANSWER_MS = 200;              // HP protocol/haier_protocol.cpp:10
const uint32_t COOLDOWN_MS = 400;            // least time between two frames sent (haier_protocol.cpp:11)
const uint32_t RX_GAP_MS = 300;              // partial frame timeout (HP transport/protocol_transport.cpp:9, 86-99)
const uint32_t MESSAGE_MS = 2000;            // between requests (ESPH haier_base.cpp:20)
const uint32_t STATUS_MS = 5000;             // status poll (haier_base.cpp:18)
const uint32_t INIT_MS = 10000;              // between version requests that failed (haier_base.cpp:19)
const uint32_t CONTROL_MS = 400;             // before a set frame (haier_base.cpp:21)
const uint32_t COMMUNICATION_MS = 60000;     // no status this long: start over (haier_base.cpp:17)
const uint8_t SET_SENDS = 6;                 // a set frame and 5 repeats (hon_climate.cpp:68, haier_protocol.cpp:328)
const uint32_t SET_REPEAT_MS = 500;          // hon_climate.cpp:69, smartair2_climate.cpp:14-15
const uint8_t SA_INIT_SENDS = 3;             // smartAir2: version and first status, 2 repeats (smartair2_climate.cpp:16)
const uint32_t SA_INIT_REPEAT_MS = 2000;     // smartair2_climate.cpp:17
// The link is up while the last valid frame is younger than this: three status polls.
const uint32_t LINK_WINDOW_MS = 16000;
// A frame identical to the one sent less than this long ago is taken as its echo: longer than its time on the wire at
// 9600 baud and a slow pass of loop(), shorter than MESSAGE_MS between requests.
const uint32_t ECHO_MS = 500;
// Set point range in C (ESPH climate.py:36-37).
const float TARGET_MIN = 16.0f;
const float TARGET_MAX = 30.0f;

// Request data. The version request carries the module's capability bits, 00 07 (ESPH hon_climate.cpp:496-499,
// smartair2_climate.cpp:135-142); 4D 01 asks for the status (smartair2_climate.cpp:152, hon_packet.h:189).
const uint8_t VERSION_DATA[] = {0x00, 0x07};
const uint8_t STATUS_QUERY[] = {0x4D, 0x01};
const size_t VERSION_ANSWER_MIN = 38;        // DeviceVersionAnswer (hon_packet.h:177-185)
const size_t VERSION_CAPS = 37;              // second capability byte of that answer
const uint8_t VERSION_CAP_CRC = 0x04;        // the unit wants CRCs (hon_climate.cpp:271-274)

int parseSwitch(const char *v) {
  if (!strcasecmp(v, "1") || !strcasecmp(v, "on") || !strcasecmp(v, "true") || !strcasecmp(v, "yes")) return 1;
  if (!strcasecmp(v, "0") || !strcasecmp(v, "off") || !strcasecmp(v, "false") || !strcasecmp(v, "no")) return 0;
  return -1;
}

const char *jsonBool(bool b) { return b ? "true" : "false"; }

// The hOn airflow positions that are not "swinging", in the source's order (ESPH hon_climate.h:30-40), by their wire
// values (hon_packet.h:7-27).
// The texts are in flash (PROGMEM) and are read with the _P calls.
const char N0[] PROGMEM = "0";
const char N1[] PROGMEM = "1";
const char N2[] PROGMEM = "2";
const char N3[] PROGMEM = "3";
const char N4[] PROGMEM = "4";
const char N5[] PROGMEM = "5";
const char N6[] PROGMEM = "6";
const char N8[] PROGMEM = "8";
const char N10[] PROGMEM = "10";
const char T_HEALTH_UP[] PROGMEM = "health up";
const char T_MAX_UP[] PROGMEM = "max up";
const char T_UP[] PROGMEM = "up";
const char T_CENTER[] PROGMEM = "center";
const char T_DOWN[] PROGMEM = "down";
const char T_MAX_DOWN[] PROGMEM = "max down";
const char T_HEALTH_DOWN[] PROGMEM = "health down";
const char T_MAX_LEFT[] PROGMEM = "max left";
const char T_LEFT[] PROGMEM = "left";
const char T_RIGHT[] PROGMEM = "right";
const char T_MAX_RIGHT[] PROGMEM = "max right";
const char *const VANES_V[] PROGMEM = {N1, N2, N4, N6, N8, N10, N3, nullptr};
const char *const VANE_V_NAMES[] PROGMEM = {T_HEALTH_UP, T_MAX_UP,   T_UP,          T_CENTER,
                                            T_DOWN,      T_MAX_DOWN, T_HEALTH_DOWN, nullptr};
const char *const VANES_H[] PROGMEM = {N3, N4, N0, N5, N6, nullptr};
const char *const VANE_H_NAMES[] PROGMEM = {T_MAX_LEFT, T_LEFT, T_CENTER, T_RIGHT, T_MAX_RIGHT, nullptr};

// The number of the option that equals v, -1 if v is none of them.
int optionValue(const char *const *options, const char *v) {
  for (size_t i = 0; options[i]; i++)
    if (!strcmp_P(v, options[i])) return atoi(v);
  return -1;
}

class HaierProtocol : public AcProtocol {
 public:
  ProtoId id() const override { return PROTO_HAIER; }
  const char *name() const override { return NAME; }
  // 9600 baud 8N1 (HP doc/usage_platformio.rst:87).
  LineSettings line() const override { return LineSettings{9600, 8, 'N', 1}; }

  // Nothing is sent here; the version request goes out from loop(), so a detector can switch to listen-only first.
  void begin() override {
    running_ = true;
    hon_ = cfg.haier_variant == 1;
    framesAtBegin_ = rxFrames_;
    rx_.drop();
    echoLen_ = 0;
    useCrc_ = false; // haier_base.cpp:47; only the hOn version answer switches it on
    vanes_ = HaierVanes{HAIER_VANE_V_CENTER, HAIER_VANE_H_CENTER};
    fanModeFan_ = CF_MEDIUM;  // fan speed of fan-only mode before one was seen (hon_climate.cpp:100)
    otherFan_ = CF_AUTO;      // hon_climate.cpp:101
    outdoorSeen_ = false;
    statusKnown_ = false;
    heard_ = false;
    fresh_ = false;
    lastError_ = "";
    clearPending();
    failed_ = replaced_ = 0;
    sentKeys_ = 0;
    codesKnown_ = false;
    cleanDue_ = false;
    cleanSend_ = CSEND_NONE;
    neutral_ = ClimateState{};
    neutral_.target = NAN;
    neutral_.room = NAN;
    neutral_.outdoor = NAN;
    startInit();
  }

  void end() override {
    running_ = false;
    dropLink();  // first: a set command on the wire is listed as failed
    active_ = false;
  }

  void loop() override {
    if (!running_ || !acUartActive()) return;
    uint32_t now = millis();

    if (heard_ && !linkUp()) dropLink();
    // Connected once but no status for a minute: start over with the version request (haier_base.cpp:244-260).
    if (phase_ == PH_READY && now - statusMs_ >= COMMUNICATION_MS) {
      dropLink();
      startInit();
    }

    // Only an empty UART buffer counts as silence: bytes that waited out a slow pass do not.
    if (rx_.partial() && acUartAvailable() == 0 && now - rxMs_ >= RX_GAP_MS) rx_.drop();
    while (acUartAvailable() > 0) {
      int c = acUartRead();
      if (c < 0) break;
      rxMs_ = now;
      bridgeForward(static_cast<uint8_t>(c));  // a TCP bridge client sees every byte of the unit
      if (rx_.push(static_cast<uint8_t>(c))) handle(now);
    }

    if (listenOnly_ || !acUartCanSend()) return;
    if (active_) {
      // HP protocol/haier_protocol.cpp:84-117: wait for the answer, then repeat or give up.
      if (waiting_ && now - sentMs_ >= ANSWER_MS) waiting_ = false;
      if (!waiting_) {
        if (left_ == 0) giveUp();
        else if (now - sentMs_ >= repeatMs_ && !cooling(now)) transmit(now);
      }
      return;
    }
    if (cooling(now)) return;
    startNext(now);
  }

  // The unit is answering: a valid frame arrived within LINK_WINDOW_MS.
  bool linkUp() const override { return heard_ && millis() - lastFrameMs_ < LINK_WINDOW_MS; }
  const ClimateState &state() const override { return neutral_; }
  // smartAir2 only: hOn reports its error code in the status.
  bool unitCodes(UnitCodes &out) const override {
    if (hon_) return false;
    out.known = codesKnown_;
    memcpy(out.bits, codes_, sizeof(codes_));
    return true;
  }
  bool busy() const override { return hasPending(pending_) || cleanDue_ || (active_ && req_ == REQ_SET); }
  KeyMask failedKeys() const override { return failed_; }
  KeyMask replacedKeys() const override { return replaced_ & failed_; }
  void numbered(uint16_t seq) override {
    if (hasPending(pending_) && !queuedSeq_) queuedSeq_ = seq;
  }
  uint16_t unfinished() const override {
    return olderSeq(hasPending(pending_) ? queuedSeq_ : 0, active_ && req_ == REQ_SET ? wireSeq_ : 0);
  }

  // Modes, both swing directions and half degrees are in both command sets (ESPH haier_base.cpp:49-55,
  // smartair2_packet.h:55, hon_packet.h:78); only hOn reports an outdoor temperature (hon_packet.h:119). Turbo and
  // quiet are flags in both command sets (smartair2_packet.h:62-63, hon_packet.h:88-89), offered as fan values.
  // The command set is the one read at begin().
  uint32_t caps() const override {
    uint32_t c = CAP_HEAT | CAP_DRY | CAP_FAN_ONLY | CAP_SWING_V | CAP_SWING_H | CAP_HALF_DEG | CAP_TURBO | CAP_QUIET;
    return hon_ ? c | CAP_OUTDOOR | CAP_SELF_CLEAN : c;
  }

  // Queued like a command and sent after the usual gap, if the unit is still off then. ESPH starts one only when no
  // cleaning runs (hon_climate.cpp:231-236).
  bool startSelfClean(String &err) override {
    if (!hon_) { err = F("not supported"); return false; }
    if (silenced(err) || !ready(err)) return false;
    if (st_.power) { err = F("self clean only while the unit is off"); return false; }
    if (st_.selfClean || st_.steriClean) { err = F("a cleaning cycle is running"); return false; }
    if (cleanDue_ || hasPending(pending_) || (active_ && req_ == REQ_SET)) { err = F("a command is under way"); return false; }
    cleanDue_ = true;
    cleanSend_ = CSEND_PENDING;
    return true;
  }
  CleanSend selfCleanOutcome() const override { return cleanSend_; }

  // The same limits in every mode (TARGET_MIN, TARGET_MAX above).
  void targetRange(ClMode, float &lo, float &hi) const override {
    lo = TARGET_MIN;
    hi = TARGET_MAX;
  }
  // The two cleaning flags are readings; applyExtra() has no key for them.
  bool extraReadOnly(const char *key) const override {
    return !strcmp(key, "self_clean") || !strcmp(key, "sterilize_clean");
  }

  // Queued field by field, the newest value of a field wins. Refused without a link and a status.
  bool apply(const ClimateCommand &in, String &err) override {
    ClimateCommand c = in;
    c.target = setPointStep(c.target, true);
    if (silenced(err)) return false;
    if (c.mode < -1 || c.mode > CL_FAN) { err = F("bad mode"); return false; }
    if (c.fan < -1 || c.fan > CF_QUIET) { err = F("bad fan"); return false; }
    if (c.swing < -1 || c.swing > CS_BOTH) { err = F("bad swing"); return false; }
    if (!std::isnan(c.target) && !(c.target >= TARGET_MIN && c.target <= TARGET_MAX)) {
      err = F("bad target (16..30)");
      return false;
    }
    if (!ready(err)) return false;
    Pending p = pending_;
    if (c.fan != -1) {
      p.byFan = c.fan == CF_TURBO || c.fan == CF_QUIET;
      p.fanAsk = c.fan == CF_TURBO ? AK_TURBO : c.fan == CF_QUIET ? AK_QUIET : 0;
    }
    if (c.mode != -1) {
      // The mode says whether the unit is on: a waiting power switch that says the opposite is replaced.
      if (p.power != -1 && (p.power == 1) != (c.mode != CL_OFF)) p.lost |= keyBit(AK_POWER);
      p.mode = c.mode;
      p.power = -1;
    }
    if (!std::isnan(c.target)) p.target = c.target;
    if (c.swing != -1) p.swing = c.swing;
    if (c.fan == CF_TURBO || c.fan == CF_QUIET) {
      // Needs a unit that is on (smartair2_climate.cpp:346-349); hOn has neither in fan-only mode
      // (hon_climate.cpp:52-53, 793-795).
      HaierSettings next = planned(expected(), p);
      if (!next.power || (hon_ && next.mode == CL_FAN)) { err = F("not allowed in this mode"); return false; }
      p.fan = -1;  // the unit keeps its fan byte below the flag
      // A turbo or quiet flag that only an earlier fan command set is replaced by this one, not lost.
      int8_t *flag = c.fan == CF_TURBO ? &p.turbo : &p.quiet;
      if (*flag != 1) p.swOn = false;
      dropQueuedOn(p, flag, pending_.byFan && !pending_.swOn);
      *flag = 1;
    } else if (c.fan != -1) {
      // A waiting "on" that a switch field asked for is lost; one that only a fan speed set is replaced by this one.
      if (!pending_.byFan || pending_.swOn) {
        if (p.turbo == 1) p.lost |= keyBit(AK_TURBO);
        if (p.quiet == 1) p.lost |= keyBit(AK_QUIET);
      }
      p.fan = c.fan;
      p.turbo = p.quiet = 0;
    }
    // "Auto doesn't work in fan only mode" (smartair2_climate.cpp:266, hon_climate.cpp:701). An auto fan asked for
    // now is refused; one queued earlier gives way to the newer mode (supersede()).
    if (c.fan == CF_AUTO) {
      const HaierSettings next = planned(expected(), p);
      if (next.power && next.mode == CL_FAN) { err = F("no auto fan in fan mode"); return false; }
    }
    // The mode and the power switch are one setting: a newer mode takes over an older power failure.
    if (c.mode != -1) failed_ &= ~keyBit(AK_POWER);
    if (c.mode != -1 || c.swing != -1) supersede(p);
    accept(commandKeys(c) & ~keyBit(AK_POWER), p);
    pending_ = p;
    lastError_ = "";
    dropClean(CSEND_REPLACED);  // the user takes the unit over: the queued clean is not sent
    return true;
  }

  // Settings of the unit; "{}" until it has reported its status. The cleaning flags are hOn readings. "beeper" is
  // the choice of this module: what the next hOn set frames carry, no status reports it. "last_error" is there while
  // a queued setting was left out of a frame and no command has been accepted since.
  void extrasJson(String &out) const override {
    if (!statusKnown_) { out = "{}"; return; }
    char buf[384];  // the longest form (hOn, all "false", with last_error) is under 340 characters
    int n = snprintf_P(buf, sizeof(buf),
                     PSTR("{\"power\":%s,\"turbo\":%s,\"quiet\":%s,\"health\":%s,\"heat_10c\":%s,\"display\":%s"),
                     jsonBool(st_.power), jsonBool(st_.turbo), jsonBool(st_.quiet), jsonBool(st_.health),
                     jsonBool(st_.tenC), jsonBool(st_.display));
    if (hon_)
      n += snprintf_P(buf + n, sizeof(buf) - n,
                    PSTR(",\"sleep\":%s,\"self_clean\":%s,\"sterilize_clean\":%s,\"beeper\":%s,\"fahrenheit\":%s,"
                    "\"lock_remote\":%s,\"vertical_louver\":%u,\"horizontal_louver\":%u"),
                    jsonBool(st_.sleep), jsonBool(st_.selfClean), jsonBool(st_.steriClean), jsonBool(beeperSetting),
                    jsonBool(st_.fahrenheit), jsonBool(st_.lockRemote), static_cast<unsigned>(st_.vaneV),
                    static_cast<unsigned>(st_.vaneH));
    if (pgm_read_byte(lastError_)) {
      char why[48];  // the texts are shorter than this
      strncpy_P(why, lastError_, sizeof(why) - 1);
      why[sizeof(why) - 1] = '\0';
      n += snprintf_P(buf + n, sizeof(buf) - n, PSTR(",\"last_error\":\"%s\""), why);
    }
    snprintf_P(buf + n, sizeof(buf) - n, PSTR("}"));
    out = buf;
  }

  // The keys applyExtra() takes: on / off settings, and for hOn the two airflow positions. sleep, beeper,
  // fahrenheit, lock_remote and the positions are hOn only.
  bool extraInfo(const char *key, ExtraInfo &out) const override {
    bool known = false;
    for (const char *k : {"power", "turbo", "quiet", "health", "heat_10c", "display"})
      known = known || !strcmp(key, k);
    if (hon_) {
      for (const char *k : {"sleep", "beeper", "fahrenheit", "lock_remote"}) known = known || !strcmp(key, k);
      const bool vertical = !strcmp(key, "vertical_louver");
      if (vertical || !strcmp(key, "horizontal_louver")) {
        out = ExtraInfo{EX_CHOICE, 0, 0, 0, vertical ? VANES_V : VANES_H, vertical ? VANE_V_NAMES : VANE_H_NAMES, "",
                        true, nullptr};
        return true;
      }
    }
    if (!known) return false;
    extraSwitch(out);
    if (!strcmp(key, "fahrenheit") || !strcmp(key, "lock_remote"))
      out.help = PSTR("Not tried on hardware: the bit is from the protocol header, the reference control code never "
                      "writes it.");  // hon_packet.h:81, 91; no write in hon_climate.cpp
    return true;
  }

  // power, turbo, quiet, health, heat_10c, display (hOn also sleep, beeper, fahrenheit, lock_remote) on or off, and
  // for hOn vertical_louver and horizontal_louver by the values of extraInfo(). Turbo, quiet, sleep and 10 C heat
  // exclude each other (smartair2_climate.cpp:351-379, hon_climate.cpp:46-64) and need a unit that is on; hOn has no
  // turbo or quiet in fan-only mode (hon_climate.cpp:52-53, 793-795). 10 C is for heat mode only
  // (hon_climate.cpp:54-56). The display is set only on a unit that is on: an off unit reports it as on whatever was
  // chosen (hon_climate.cpp:1184, smartair2_climate.cpp:459). An airflow position needs the swing of its direction
  // off (hon_climate.cpp:775-790). beeper says whether the unit beeps on the set frames sent from now on
  // (hon_climate.cpp:801); it sends nothing by itself and starts off after a restart.
  bool applyExtra(const String &key, const String &val, String &err) override {
    if (silenced(err)) return false;
    const char *k = key.c_str();
    Pending p = pending_;
    int8_t *field = nullptr;
    const char *const *options = nullptr;
    ApiKey which = AK_BEEPER;
    const bool isBeeper = hon_ && !strcmp(k, "beeper");
    if (!strcmp(k, "power")) { field = &p.power; which = AK_POWER; }
    else if (!strcmp(k, "turbo")) { field = &p.turbo; which = AK_TURBO; }
    else if (!strcmp(k, "quiet")) { field = &p.quiet; which = AK_QUIET; }
    else if (!strcmp(k, "health")) { field = &p.health; which = AK_HEALTH; }
    else if (hon_ && !strcmp(k, "sleep")) { field = &p.sleep; which = AK_SLEEP; }
    else if (!strcmp(k, "heat_10c")) { field = &p.tenC; which = AK_HEAT_10C; }
    else if (!strcmp(k, "display")) { field = &p.display; which = AK_DISPLAY; }
    else if (hon_ && !strcmp(k, "fahrenheit")) { field = &p.fahrenheit; which = AK_FAHRENHEIT; }
    else if (hon_ && !strcmp(k, "lock_remote")) { field = &p.lockRemote; which = AK_LOCK_REMOTE; }
    else if (hon_ && !strcmp(k, "vertical_louver")) { field = &p.vaneV; options = VANES_V; which = AK_VERTICAL_LOUVER; }
    else if (hon_ && !strcmp(k, "horizontal_louver")) { field = &p.vaneH; options = VANES_H; which = AK_HORIZONTAL_LOUVER; }
    else if (!isBeeper) { err = F("unknown key"); return false; }
    const int on = options ? optionValue(options, val.c_str()) : parseSwitch(val.c_str());
    if (on < 0) { err = F("bad value"); return false; }
    if (!ready(err)) return false;
    if (isBeeper) {
      beeperSetting = on == 1;
      failed_ &= ~keyBit(AK_BEEPER);
      lastError_ = "";
      return true;
    }
    if (field == &p.display && !planned(expected(), p).power) { err = F("not allowed while off"); return false; }
    if (options) {
      const int8_t swing = planned(expected(), p).swing;
      if (field == &p.vaneV && (swing == CS_VERTICAL || swing == CS_BOTH)) {
        err = F("vertical swing is on");
        return false;
      }
      if (field == &p.vaneH && (swing == CS_HORIZONTAL || swing == CS_BOTH)) {
        err = F("horizontal swing is on");
        return false;
      }
    }
    const bool was = *field == 1;
    if (on && (field == &p.turbo || field == &p.quiet || field == &p.sleep || field == &p.tenC)) {
      HaierSettings next = planned(expected(), p);
      bool fanFlag = field == &p.turbo || field == &p.quiet;
      if (!next.power || (hon_ && fanFlag && next.mode == CL_FAN) || (field == &p.tenC && next.mode != CL_HEAT)) {
        err = F("not allowed in this mode");
        return false;
      }
      dropQueuedOn(p, field);  // the newest of the four wins
      // Turbo and quiet are what the unit reports as the fan speed: a waiting one has lost (Addendum 18, C2).
      if (fanFlag && p.fan != -1) {
        p.fan = -1;
        p.lost |= keyBit(AK_FAN);
      }
    }
    // Switched off, the flag that a waiting fan value asked for is gone, and that fan value with it.
    if (!on && was && p.byFan && (field == &p.turbo || field == &p.quiet)) p.lost |= keyBit(AK_FAN);
    *field = static_cast<int8_t>(on);
    // A queued mode that says the opposite of a newer power switch is dropped.
    if (field == &p.power && p.mode != -1 && (p.mode != CL_OFF) != (on == 1)) {
      p.mode = -1;
      p.lost |= keyBit(AK_MODE);
    }
    // The mode and the power switch are one setting: a newer power command takes over an older mode failure.
    if (which == AK_POWER) failed_ &= ~keyBit(AK_MODE);
    if (field == &p.power) supersede(p);
    accept(keyBit(which), p);
    if (which == AK_TURBO || which == AK_QUIET) {
      // The fan command's flag stays its own unless this field switches it off or the other one on.
      p.byFan &= on == was;
      p.swOn |= on;  // apply() clears it when a fan speed sets a flag that was not queued on
      // The switch of the flag that the queued fan value asked for is on again: the frame carries that value.
      if (on && p.fanAsk == which) {
        accept(keyBit(AK_FAN), p);
        p.byFan = true;
      }
    }
    pending_ = p;
    lastError_ = "";
    dropClean(CSEND_REPLACED);
    return true;
  }

  // The status query without CRC; it changes nothing on the unit.
  size_t probe(uint8_t *out, size_t max) const override {
    if (max < HAIER_PROBE_LEN) return 0;
    return haierBuild(HAIER_T_CONTROL, STATUS_QUERY, sizeof(STATUS_QUERY), false, out);
  }
  bool frameSeen() const override { return rxFrames_ != framesAtBegin_; }
  void probeSent(const uint8_t *f, size_t n) override { noteSent(f, n); }

  uint32_t matchCount() const override { return rxFrames_ - framesAtBegin_; }

  // Listen-only (detection) and paused (TCP bridge) both mean that nothing is transmitted: the request on the wire and
  // the queued command are dropped, receiving and decoding go on. When sending is allowed again the link starts over
  // with the version request.
  void setListenOnly(bool on) override {
    detecting_ = on;
    updateSilence();
  }
  void setPaused(bool on) override {
    paused_ = on;
    updateSilence();
  }
  uint32_t trafficCount() const override { return rxFrames_ + txFrames_ + rx_.junk(); }

 private:
  // ESPH haier_base.h:81-97, reduced to the steps used here.
  enum Phase : uint8_t { PH_VERSION, PH_DEVICE_ID, PH_FIRST_STATUS, PH_READY };
  enum Request : uint8_t { REQ_VERSION, REQ_DEVICE_ID, REQ_STATUS, REQ_SET };

  struct Pending {
    int8_t mode;  // ClMode
    float target;
    int8_t fan;
    int8_t swing;
    int8_t power, turbo, quiet, sleep, health, tenC;  // flags: 0 / 1, -1 = leave
    int8_t display, fahrenheit, lockRemote;           // flags: 0 / 1, -1 = leave
    int8_t vaneV, vaneH;                              // airflow positions, -1 = leave
    uint32_t lost;        // keyBit()s this command takes out of the queue, until accept() counts them
    bool byFan;           // turbo or quiet was asked for as a fan speed: its key is "fan"
    bool swOn;            // a turbo or quiet field asked for the queued "on" too
    uint8_t fanAsk;       // AK_TURBO or AK_QUIET while the newest queued fan value is that flag, else 0
  };

  void updateSilence() {
    bool silent = detecting_ || paused_;
    if (silent && !listenOnly_) {
      dropKeys();
      active_ = false;
      clearPending();
      dropClean(CSEND_SILENCED);
    } else if (!silent && listenOnly_) {
      startInit();
    }
    listenOnly_ = silent;
  }
  // A command cannot be taken while nothing may or can be sent; err says why.
  bool silenced(String &err) const {
    if (listenOnly_) {
      if (paused_) err = F("TCP bridge connected");
      else err = F("listen only");
      return true;
    }
    if (acUartCanSend()) return false;
    err = F("no TX pin");
    return true;
  }

  // Remember a frame written to the line, in the logical form the receiver delivers: with TX looped to RX the module's
  // own queries would count as the unit's.
  void noteSent(const uint8_t *f, size_t n) {
    echoLen_ = 0;
    if (n < 2 || n > sizeof(echo_)) return;
    memcpy(echo_, f, 2);  // FF FF
    int body = haierUnstuff(f + 2, n - 2, echo_ + 2);
    if (body >= 0) echoLen_ = static_cast<size_t>(body) + 2;
    echoMs_ = millis();
  }
  bool isEcho() const {
    return rx_.size() == echoLen_ && millis() - echoMs_ < ECHO_MS && !memcmp(rx_.data(), echo_, echoLen_);
  }

  // A command for keys was taken, p is the queue it makes: what failed before for these settings is over, and what
  // it replaced in the queue has failed.
  void accept(uint32_t keys, Pending &p) {
    failed_ = (failed_ | p.lost) & ~keys;  // the key this command names is its newest
    replaced_ = (replaced_ | p.lost) & ~keys;
    queuedKeys_ = (queuedKeys_ & ~p.lost) | keys;
    p.lost = 0;
  }
  // Everything queued and the set command on the wire will not be confirmed.
  void dropKeys() { failed_ |= queuedKeys_ | (active_ && req_ == REQ_SET ? sentKeys_ : 0); }
  void clearPending() { queuedSeq_ = 0; queuedKeys_ = 0; pending_ = Pending{-1, NAN, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1}; }
  // Turbo, quiet, sleep and 10 C heat exclude each other: a newer "on" drops an older queued "on" of the four. A queued
  // "off" stays, or switching another one on and off again before the frame leaves would lose it.
  // fanAgain: a fan command replaces the turbo or quiet that the fan command before it asked for.
  static void dropQueuedOn(Pending &p, const int8_t *keep, bool fanAgain = false) {
    for (int8_t *f : {&p.turbo, &p.quiet, &p.sleep, &p.tenC}) {
      if (*f != 1) continue;
      *f = -1;
      if (f == keep) continue;  // asked for again
      if (fanAgain && (f == &p.turbo || f == &p.quiet)) continue;
      p.lost |= keyBit(f == &p.turbo ? AK_TURBO : f == &p.quiet ? AK_QUIET : f == &p.sleep ? AK_SLEEP : AK_HEAT_10C);
      if (p.byFan && (f == &p.turbo || f == &p.quiet)) p.lost |= keyBit(AK_FAN);
    }
  }
  // Takes out of p every queued setting that is not in what want asks of the unit, and returns its keys. why says
  // which, nullptr if nothing: the conditions run from last to first, so the first of them gives the text. An off unit
  // reports the display as on whatever was chosen (hon_climate.cpp:1184, smartair2_climate.cpp:459).
  static uint32_t takeNotSent(Pending &p, const HaierSettings &want, const char *&why) {
    const uint32_t fan = p.byFan ? keyBit(AK_FAN) : 0;
    uint32_t k = 0;
    why = nullptr;
    if (p.fan == CF_AUTO && want.power && want.mode == CL_FAN) {
      k |= keyBit(AK_FAN);
      why = PSTR("fan speed not sent");
      p.fan = -1;
    }
    if (p.tenC == 1 && !want.tenC) { k |= keyBit(AK_HEAT_10C); why = PSTR("heat_10c not sent"); p.tenC = -1; }
    if (p.sleep == 1 && !want.sleep) { k |= keyBit(AK_SLEEP); why = PSTR("sleep not sent"); p.sleep = -1; }
    if (p.quiet == 1 && !want.quiet) { k |= keyBit(AK_QUIET) | fan; why = PSTR("quiet not sent"); p.quiet = -1; }
    if (p.turbo == 1 && !want.turbo) { k |= keyBit(AK_TURBO) | fan; why = PSTR("turbo not sent"); p.turbo = -1; }
    if (p.vaneH != -1 && want.vaneH != p.vaneH) {
      k |= keyBit(AK_HORIZONTAL_LOUVER);
      why = PSTR("horizontal_louver not sent");
      p.vaneH = -1;
    }
    if (p.vaneV != -1 && want.vaneV != p.vaneV) {
      k |= keyBit(AK_VERTICAL_LOUVER);
      why = PSTR("vertical_louver not sent");
      p.vaneV = -1;
    }
    if (p.display != -1 && !want.power) {
      k |= keyBit(AK_DISPLAY);
      why = PSTR("display not sent, unit off");
      p.display = -1;
    }
    return k;
  }
  // A queued mode, power switch or swing rules out waiting settings at once, whatever the unit's state: they are what
  // a unit that is on, in heat mode and not swinging could take but for these three.
  void supersede(Pending &p) const {
    HaierSettings want{};
    want.power = p.power != 0 && p.mode != CL_OFF;
    // A power switch turned on brings the unit back in the mode it is set to.
    want.mode = p.mode != -1 ? p.mode : p.power == 1 ? expected().mode : static_cast<int8_t>(CL_HEAT);
    want.tenC = want.power && want.mode == CL_HEAT;
    want.sleep = want.power;
    want.turbo = want.quiet = want.power && !(hon_ && want.mode == CL_FAN);
    // A position keeps its value unless its swing is queued on; 0xFF is no position.
    want.vaneV = p.swing == CS_VERTICAL || p.swing == CS_BOTH ? 0xFF : p.vaneV;
    want.vaneH = p.swing == CS_HORIZONTAL || p.swing == CS_BOTH ? 0xFF : p.vaneH;
    const bool heatOnly = p.tenC == 1;
    const char *why;
    p.lost |= takeNotSent(p, want, why);
    // A replaced "10 C on" still ends the bit the unit has, as the new mode does.
    if (heatOnly && p.tenC == -1 && want.power) p.tenC = 0;
  }
  // Less than COOLDOWN_MS since the last frame of any kind, confirmations included.
  bool cooling(uint32_t now) const { return everSent_ && now - coolMs_ < COOLDOWN_MS; }
  static bool hasPending(const Pending &p) {
    return p.mode != -1 || !std::isnan(p.target) || p.fan != -1 || p.swing != -1 || p.power != -1 || p.turbo != -1 ||
           p.quiet != -1 || p.sleep != -1 || p.health != -1 || p.tenC != -1 || p.display != -1 ||
           p.fahrenheit != -1 || p.lockRemote != -1 || p.vaneV != -1 || p.vaneH != -1;
  }
  // Only the power state changes, by the extra or by mode off: that has a frame of its own.
  static bool powerOnly(const Pending &p) {
    bool others = !std::isnan(p.target) || p.fan != -1 || p.swing != -1 || p.turbo != -1 || p.quiet != -1 ||
                  p.sleep != -1 || p.health != -1 || p.tenC != -1 || p.display != -1 || p.fahrenheit != -1 ||
                  p.lockRemote != -1 || p.vaneV != -1 || p.vaneH != -1;
    if (others) return false;
    return p.mode == -1 ? p.power != -1 : p.mode == CL_OFF && p.power != 1;
  }

  void startInit() {
    phase_ = PH_VERSION;
    initNow_ = true;
    active_ = false;
  }
  // Forget the link: no command waits for a unit that is not there.
  void dropLink() {
    heard_ = false;
    fresh_ = false;
    neutral_.errorKnown = false;  // read again with the next status
    codesKnown_ = false;          // and the unit codes with the next report
    dropKeys();
    clearPending();
    dropClean(CSEND_NO_LINK);
    if (active_ && req_ == REQ_SET) active_ = false;
  }
  // A clean that waits to be sent is not going to be; why says so.
  void dropClean(CleanSend why) {
    if (!cleanDue_) return;
    cleanDue_ = false;
    cleanSend_ = why;
  }
  bool ready(String &err) const {
    if (linkUp() && fresh_) return true;
    err = F("no status from the unit");
    return false;
  }

  // What the unit is set to, or is about to be: the set command on the wire, else the last status.
  HaierSettings expected() const { return active_ && req_ == REQ_SET ? sent_ : st_; }

  // The queued fields put on top of from.
  HaierSettings planned(const HaierSettings &from, const Pending &p) const {
    HaierSettings n = from;
    if (p.power != -1) n.power = p.power == 1;
    if (p.mode == CL_OFF) n.power = false;
    else if (p.mode != -1) {
      n.power = true;
      n.mode = p.mode;
    }
    if (p.swing != -1) n.swing = p.swing;
    if (!std::isnan(p.target)) n.target = p.target;
    if (p.health != -1) n.health = p.health == 1;
    if (p.display != -1) n.display = p.display == 1;
    if (p.fahrenheit != -1) n.fahrenheit = p.fahrenheit == 1;
    if (p.lockRemote != -1) n.lockRemote = p.lockRemote == 1;
    // A position queued before the swing of its direction was switched on is dropped (hon_climate.cpp:775-790).
    if (p.vaneV != -1 && n.swing != CS_VERTICAL && n.swing != CS_BOTH) n.vaneV = static_cast<uint8_t>(p.vaneV);
    if (p.vaneH != -1 && n.swing != CS_HORIZONTAL && n.swing != CS_BOTH) n.vaneH = static_cast<uint8_t>(p.vaneH);
    n.beeper = beeperSetting;
    // Fan: the one asked for, else on a mode change the one last used in fan-only or in the other modes
    // (smartair2_climate.cpp:251-272, 426-432).
    if (p.fan != -1) n.fan = p.fan;
    else if (n.mode != from.mode && n.mode == CL_FAN) n.fan = fanModeFan_;
    else if (n.mode != from.mode && from.mode == CL_FAN) n.fan = otherFan_;
    // An auto fan queued while the unit was off does not follow it into fan-only mode.
    if (n.power && n.mode == CL_FAN && p.fan == CF_AUTO) n.fan = fanModeFan_;
    // Turbo, quiet, sleep, 10 C heat: one at a time. The 10 C bit stays as the unit reported it unless the command
    // changes it: by the heat_10c extra, or by choosing turbo, quiet or sleep on a unit that is on
    // (smartair2_climate.cpp:346-364, hon_climate.cpp:46-58, 763-770). A queued "10 C on" that reaches a powered unit
    // writes the bit in heat mode and clears it in any mode but heat (smartair2_climate.cpp:367-371,
    // hon_climate.cpp:54-56, 770).
    if (p.tenC == 0) n.tenC = false;
    else if (p.tenC == 1 && n.power) n.tenC = n.mode == CL_HEAT;
    if (n.power && (p.turbo == 1 || p.quiet == 1 || p.sleep == 1)) n.tenC = false;
    if (p.tenC == 1) n.turbo = n.quiet = n.sleep = false;
    if (p.turbo == 1) { n.turbo = true; n.quiet = n.sleep = false; }
    else if (p.quiet == 1) { n.quiet = true; n.turbo = n.sleep = false; }
    else if (p.sleep == 1) { n.sleep = true; n.turbo = n.quiet = false; }
    if (p.turbo == 0) n.turbo = false;
    if (p.quiet == 0) n.quiet = false;
    if (p.sleep == 0) n.sleep = false;
    // None of them on a unit that is off; hOn also has no turbo and quiet in fan-only mode
    // (smartair2_climate.cpp:346-349, hon_climate.cpp:763-766, 793-795).
    if (!n.power) n.turbo = n.quiet = n.sleep = false;
    if (hon_ && n.mode == CL_FAN) n.turbo = n.quiet = false;
    return n;
  }

  static bool same(const HaierSettings &a, const HaierSettings &b) {
    return a.power == b.power && a.mode == b.mode && a.fan == b.fan && a.swing == b.swing &&
           std::fabs(a.target - b.target) < 0.25f && a.turbo == b.turbo && a.quiet == b.quiet && a.sleep == b.sleep &&
           a.health == b.health && a.tenC == b.tenC && a.display == b.display && a.fahrenheit == b.fahrenheit &&
           a.lockRemote == b.lockRemote && a.vaneV == b.vaneV && a.vaneH == b.vaneH;  // the beeper is no setting
  }

  // Nothing is outstanding: send what is due, a set command before a poll.
  void startNext(uint32_t now) {
    switch (phase_) {
      case PH_VERSION:
        if (!initNow_ && now - reqMs_ < INIT_MS) return;
        initNow_ = false;
        request(REQ_VERSION, HAIER_T_VERSION, VERSION_DATA, sizeof(VERSION_DATA), hon_ ? 1 : SA_INIT_SENDS,
                SA_INIT_REPEAT_MS, now);
        return;
      case PH_DEVICE_ID:
        if (now - reqMs_ >= MESSAGE_MS) request(REQ_DEVICE_ID, HAIER_T_DEVICE_ID, nullptr, 0, 1, COOLDOWN_MS, now);
        return;
      case PH_FIRST_STATUS:
        if (now - reqMs_ >= MESSAGE_MS)
          request(REQ_STATUS, HAIER_T_CONTROL, STATUS_QUERY, sizeof(STATUS_QUERY), hon_ ? 1 : SA_INIT_SENDS,
                  SA_INIT_REPEAT_MS, now);
        return;
      case PH_READY:
        break;
    }
    if (fresh_ && hasPending(pending_)) {
      if (now - reqMs_ >= CONTROL_MS) sendCommand(now);
      return;
    }
    if (fresh_ && cleanDue_) {
      if (now - reqMs_ >= CONTROL_MS) sendSelfClean(now);
      return;
    }
    if (pollNow_ || (now - pollMs_ >= STATUS_MS && now - reqMs_ >= MESSAGE_MS)) {
      pollNow_ = false;
      request(REQ_STATUS, HAIER_T_CONTROL, STATUS_QUERY, sizeof(STATUS_QUERY), 1, COOLDOWN_MS, now);
    }
  }

  // The queued command as one power frame or one set frame built from the last status.
  void sendCommand(uint32_t now) {
    HaierSettings want = planned(st_, pending_);
    bool power = powerOnly(pending_);
    // Said here, when the frame is made: the commands of one request can no longer clear it.
    const char *why;
    const uint32_t lost = takeNotSent(pending_, want, why);
    if (why) lastError_ = why;
    failed_ |= lost;
    const uint32_t keys = queuedKeys_ & ~lost;
    wireSeq_ = queuedSeq_;
    clearPending();
    if (same(want, st_)) return;
    uint8_t d[2 + HAIER_CTL_MAX];
    size_t n;
    if (power) {
      if (hon_) {
        // Single parameter 01 = power, value 00 01 or 00 00 (hon_climate.cpp:623-635, hon_packet.h:40, 193).
        d[0] = 0x5D;
        d[1] = 0x01;
        d[2] = 0x00;
        d[3] = want.power ? 0x01 : 0x00;
        n = 4;
      } else {
        // 4D 02 = on, 4D 03 = off (smartair2_climate.cpp:226-234).
        d[0] = 0x4D;
        d[1] = want.power ? 0x02 : 0x03;
        n = 2;
      }
    } else {
      // smartAir2: 4D 5F + 24 bytes (smartair2_climate.cpp:386). hOn: 60 01 + 10 bytes (hon_climate.cpp:805-807,
      // hon_packet.h:195).
      d[0] = hon_ ? 0x60 : 0x4D;
      d[1] = hon_ ? 0x01 : 0x5F;
      size_t ctl = hon_ ? HAIER_HON_CTL : HAIER_SMARTAIR2_CTL;
      memcpy(d + 2, ctl_, ctl);
      haierEncodeControl(hon_, st_, want, vanes_, d + 2);
      n = 2 + ctl;
    }
    sent_ = want;
    sentKeys_ = keys;
    request(REQ_SET, HAIER_T_CONTROL, d, n, SET_SENDS, SET_REPEAT_MS, now);
  }

  // The self clean frame: 60 01 + the 10 control bytes (hon_climate.cpp:1586-1602). Dropped if the unit has been
  // switched on since it was asked for.
  void sendSelfClean(uint32_t now) {
    if (st_.power || st_.selfClean || st_.steriClean) {
      dropClean(CSEND_RUNNING);
      return;
    }
    cleanDue_ = false;
    uint8_t d[2 + HAIER_HON_CTL];
    d[0] = 0x60;
    d[1] = 0x01;
    memcpy(d + 2, ctl_, HAIER_HON_CTL);
    haierEncodeSelfClean(d + 2);
    // What the frame asks for, so that a command given before the answer is planned on top of it.
    sent_ = st_;
    sent_.power = true;
    sent_.mode = CL_DRY;
    sent_.target = 22.0f;  // control byte 0 = 06, offset 16
    sent_.swing = CS_OFF;
    sent_.vaneV = HAIER_VANE_V_CENTER;
    sent_.vaneH = HAIER_VANE_H_CENTER;
    sent_.selfClean = true;
    sentKeys_ = 0;  // the self clean names no setting
    wireSeq_ = 0;
    request(REQ_SET, HAIER_T_CONTROL, d, sizeof(d), SET_SENDS, SET_REPEAT_MS, now);
    cleanSend_ = CSEND_SENT;  // request() has written the frame; what the unit does after the clean is its own affair
  }

  // Frame a request and send it for the first time. sends counts all transmissions.
  void request(Request r, uint8_t type, const uint8_t *data, size_t n, uint8_t sends, uint32_t repeatMs, uint32_t now) {
    wireLen_ = haierBuild(type, data, n, useCrc_, wire_);
    req_ = r;
    active_ = true;
    left_ = sends;
    repeatMs_ = repeatMs;
    reqMs_ = now;
    if (r == REQ_STATUS) pollMs_ = now;
    transmit(now);
  }

  void transmit(uint32_t now) {
    write(wire_, wireLen_, now);
    left_--;
    waiting_ = true;
  }

  void write(const uint8_t *f, size_t n, uint32_t now) {
    acUartWrite(f, n);
    noteSent(f, n);
    txFrames_++;
    sentMs_ = now;
    coolMs_ = now;
    everSent_ = true;
  }

  // The set command on the wire failed. A newer value that waits is not failed; a queued mode or power command stands
  // for both of them.
  void failUnanswered() {
    uint32_t newer = queuedKeys_;
    if (newer & (keyBit(AK_MODE) | keyBit(AK_POWER))) newer |= keyBit(AK_MODE) | keyBit(AK_POWER);
    failed_ |= sentKeys_ & ~newer;
  }

  // All sends went unanswered.
  void giveUp() {
    active_ = false;
    switch (req_) {
      case REQ_VERSION:
        // smartAir2 goes on to the status without a version (smartair2_climate.cpp:91-101); hOn tries again.
        if (!hon_) phase_ = PH_FIRST_STATUS;
        break;
      case REQ_DEVICE_ID:
        phase_ = PH_VERSION;  // haier_base.cpp:216-224
        break;
      case REQ_STATUS:
        if (phase_ == PH_FIRST_STATUS) phase_ = PH_VERSION;
        break;
      case REQ_SET:
        failUnanswered();
        pollNow_ = true;  // find out what the unit did
        break;
    }
  }

  // A valid frame in rx_.
  void handle(uint32_t now) {
    const uint8_t *f = rx_.data();
    if (isEcho()) return;
    rxFrames_++;
    heard_ = true;
    lastFrameMs_ = now;
    uint8_t type = f[HAIER_OFS_TYPE];
    const uint8_t *data = f + HAIER_OFS_DATA;
    size_t n = f[HAIER_OFS_LEN] - HAIER_MIN_LEN;
    // The dongle does not answer it: the confirm below and its source are the hOn handler's. Read while listening too.
    if (type == HAIER_T_ALARM && !hon_) {
      takeAlarm(data, n);
      return;
    }
    // An alarm report is confirmed, with a CRC if it had one (hon_climate.cpp:412-423,
    // haier_protocol.cpp:246-249).
    if (type == HAIER_T_ALARM) {
      if (!hon_ || listenOnly_ || !acUartCanSend()) return;
      uint8_t out[32];
      size_t len = haierBuild(HAIER_T_CONFIRM, nullptr, 0, f[HAIER_OFS_FLAGS] & HAIER_CRC_FLAG, out);
      acUartWrite(out, len);
      noteSent(out, len);
      txFrames_++;
      // An answer starts the cooldown too (HP protocol/haier_protocol.cpp:198, 241); the request on the wire keeps
      // its own send time.
      coolMs_ = now;
      everSent_ = true;
      return;
    }
    if (active_ && waiting_) {
      switch (req_) {
        case REQ_VERSION:
          if (!hon_) {
            // Any answer will do (smartair2_climate.cpp:74-89).
            active_ = false;
            phase_ = PH_FIRST_STATUS;
          } else if (type == HAIER_T_VERSION_RESP && n >= VERSION_ANSWER_MIN) {
            useCrc_ = data[VERSION_CAPS] & VERSION_CAP_CRC;
            active_ = false;
            phase_ = PH_DEVICE_ID;
          } else if (type == HAIER_T_INVALID) {
            active_ = false;  // next try after INIT_MS (hon_climate.cpp:251-256)
          }
          return;
        case REQ_DEVICE_ID:
          if (type == HAIER_T_DEVICE_ID_RESP) {
            active_ = false;
            phase_ = PH_FIRST_STATUS;
          } else if (type == HAIER_T_INVALID) {
            active_ = false;
            phase_ = PH_VERSION;
          }
          return;
        case REQ_STATUS:
        case REQ_SET:
          if (type == HAIER_T_STATUS && takeStatus(data, n, now)) {
            active_ = false;
            phase_ = PH_READY;
          } else if (type == HAIER_T_INVALID && req_ == REQ_SET) {
            active_ = false;  // the command is dropped (smartair2_climate.cpp:66-70, hon_climate.cpp:363-368)
            failUnanswered();
            pollNow_ = true;
          }
          return;
      }
    }
    // A status nobody here waits for: a late answer, or the answer to another master while listening.
    if (type == HAIER_T_STATUS) takeStatus(data, n, now);
  }

  // A smartAir2 alarm report: data 0F 5A and a bitmap that is one big-endian number, so that code 0 is bit 0 of its
  // last byte (HAIS PROTOCOL.md:330, uss.py:1881). Held until the next report or a lost link; how often a unit sends
  // one, and whether it sends a cleared one, is not known. A report without a bitmap is ignored. One with a code that
  // does not fit UnitCodes makes the codes unknown, so that it is never shown as "none".
  void takeAlarm(const uint8_t *data, size_t n) {
    if (n < 2 || data[0] != 0x0F || data[1] != 0x5A) return;
    const size_t len = n - 2;
    if (!len) return;
    uint8_t bits[sizeof(codes_)] = {};
    for (size_t i = 0; i < len; i++) {
      const uint8_t v = data[n - 1 - i];  // codes 8 i .. 8 i + 7
      if (i < sizeof(bits)) bits[i] = v;
      else if (v) {
        codesKnown_ = false;
        return;
      }
    }
    memcpy(codes_, bits, sizeof(codes_));
    codesKnown_ = true;
  }

  // Decode status data; false if it is not a status of the configured command set.
  bool takeStatus(const uint8_t *data, size_t n, uint32_t now) {
    HaierSettings s;
    if (!haierDecodeStatus(hon_, data, n, s, ctl_, vanes_)) return false;
    // Once an outdoor value was seen, 0 is a reading too (hon_climate.cpp:1106-1112).
    if (!std::isnan(s.outdoor)) outdoorSeen_ = true;
    else if (hon_ && outdoorSeen_) s.outdoor = -64.0f;
    st_ = s;
    statusKnown_ = true;
    fresh_ = true;
    statusMs_ = now;
    if (s.fan >= 0) {
      if (s.mode != CL_FAN) otherFan_ = s.fan;
      else if (s.fan != CF_AUTO) fanModeFan_ = s.fan;
    }
    neutral_.valid = !s.power || s.mode >= 0;
    neutral_.mode = !s.power || s.mode < 0 ? CL_OFF : static_cast<ClMode>(s.mode);
    neutral_.target = s.target;
    // Turbo and quiet are flags beside the fan byte; while one is set it is the fan setting of the unit.
    if (s.turbo) neutral_.fan = CF_TURBO;
    else if (s.quiet) neutral_.fan = CF_QUIET;
    else if (s.fan >= 0) neutral_.fan = static_cast<ClFan>(s.fan);
    neutral_.swing = static_cast<ClSwing>(s.swing);
    neutral_.room = s.room;
    neutral_.outdoor = s.outdoor;
    neutral_.error = s.error;
    neutral_.errorKnown = hon_;  // hOn reads the unit's error byte (haier_frame.cpp, decodeHon); smartAir2 has none
    neutral_.ms = now;
    return true;
  }

  bool running_ = false;
  bool listenOnly_ = false;  // nothing is transmitted: detecting_ or paused_
  bool detecting_ = false;   // set by setListenOnly()
  bool paused_ = false;      // set by setPaused()
  bool hon_ = false;
  uint8_t codes_[sizeof(UnitCodes::bits)] = {};  // smartAir2: the bitmap of the last alarm report
  bool codesKnown_ = false;
  bool useCrc_ = false;
  HaierReceiver rx_;
  uint32_t rxMs_ = 0;    // millis() of the last byte received
  uint8_t echo_[80];     // the frame written to the line last, unstuffed (as long as wire_ at most)
  size_t echoLen_ = 0;
  uint32_t echoMs_ = 0;  // when it was written
  Phase phase_ = PH_VERSION;
  bool initNow_ = true;  // the next version request does not wait INIT_MS
  bool pollNow_ = false;
  // The request on the wire. The longest is the smartAir2 set frame, 26 data bytes; with every byte stuffed it stays
  // under this size.
  uint8_t wire_[80];
  size_t wireLen_ = 0;
  Request req_ = REQ_VERSION;
  bool active_ = false;    // a request is not yet answered or given up
  bool waiting_ = false;   // inside the answer time of its last send
  uint8_t left_ = 0;       // sends still allowed
  uint32_t repeatMs_ = 0;  // least time between its sends
  uint32_t reqMs_ = 0;     // first send of the last request
  uint32_t sentMs_ = 0;    // last send of a request
  uint32_t coolMs_ = 0;    // last send of any frame
  bool everSent_ = false;
  uint32_t pollMs_ = 0;    // last status request
  HaierSettings sent_ = {};  // what the set command on the wire asks for
  bool heard_ = false;       // a valid frame since the link was last dropped
  uint32_t lastFrameMs_ = 0;
  bool fresh_ = false;       // a status since the link was last dropped
  bool cleanDue_ = false;    // a self clean waits to be sent
  CleanSend cleanSend_ = CSEND_NONE;  // what became of the clean queued last
  bool statusKnown_ = false;  // a status since begin()
  uint32_t statusMs_ = 0;
  HaierSettings st_ = {};
  uint8_t ctl_[HAIER_CTL_MAX] = {0};  // control bytes of the last status
  HaierVanes vanes_ = {HAIER_VANE_V_CENTER, HAIER_VANE_H_CENTER};
  int8_t fanModeFan_ = CF_MEDIUM;
  int8_t otherFan_ = CF_AUTO;
  bool outdoorSeen_ = false;
  Pending pending_ = {-1, NAN, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
  const char *lastError_ = "";  // in flash: the queued setting that was not sent, "" if there is nothing to report
  uint32_t failed_ = 0;      // failedKeys()
  uint32_t replaced_ = 0;    // replacedKeys()
  uint32_t queuedKeys_ = 0;  // the keys of what is queued
  uint32_t sentKeys_ = 0;    // the keys of the set command on the wire
  uint16_t queuedSeq_ = 0, wireSeq_ = 0;  // the oldest command number (numbered()) queued and on the wire
  ClimateState neutral_ = {};
  uint32_t rxFrames_ = 0, txFrames_ = 0;
  uint32_t framesAtBegin_ = 0;
};

AcProtocol *create() { return new (std::nothrow) HaierProtocol; }

// The heap model counts the running module's block (tls_budget.h).
#ifdef ARDUINO_ARCH_ESP8266
static_assert(sizeof(HaierProtocol) + 8 <= tlsbudget::MODULE_HEAP, "tls_budget.h counts a smaller protocol module");
#endif

}  // namespace

const ProtoModule haierModule = {PROTO_HAIER, NAME, create};
