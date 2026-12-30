// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// proto_tcl.cpp - link driver of the TCL UART protocol. The dongle speaks first: it polls the status every 5 s and
// sends set frames; the unit answers both with a status frame. Sources as in tcl_frame.h (TCLAC, PROTO, ACH).
#include "proto_tcl.h"
#include <new>
#ifdef ARDUINO_ARCH_ESP8266
#include "../hal/esp8266/tls_budget.h"
#endif
#include "tcl_frame.h"
#include "../acuart.h"
#include "../bridge.h"
#include <cmath>
#include <initializer_list>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

namespace {

const char NAME[] = "TCL";
bool beeperSetting = false;  // kept while the module does not exist, as across begin()

const uint32_t POLL_MS = 5000;  // status poll period (TCLAC tclac.h:150)
// The unit handles one request at a time and drops one sent before its answer; the answer comes about 300 ms after
// the request (PROTO:42-45). The next request waits for the answer or for this long.
const uint32_t ANSWER_MS = 1000;
const uint8_t SET_SENDS = 3;    // a set frame and 2 repeats; it carries the whole state, so a repeat is harmless
// The link is up while the last valid frame is younger than this: three polls.
const uint32_t LINK_WINDOW_MS = 16000;
// A partial frame is dropped when the line stays silent this long. One byte takes about 1.15 ms at 9600 8E1, so the
// longest frame (68 bytes) takes under 80 ms.
const uint32_t RX_GAP_MS = 100;

int parseSwitch(const char *v) {
  if (!strcasecmp(v, "1") || !strcasecmp(v, "on") || !strcasecmp(v, "true") || !strcasecmp(v, "yes")) return 1;
  if (!strcasecmp(v, "0") || !strcasecmp(v, "off") || !strcasecmp(v, "false") || !strcasecmp(v, "no")) return 0;
  return -1;
}

const char *jsonBool(bool b) { return b ? "true" : "false"; }

// The choice settings and the values each takes, in the order shown. The values are the numbers the unit's status
// carries. Louver positions (PROTO:133, 135) and swing ranges (PROTO:132, 134; range 0 is "no range" and comes with
// the swing setting, so it is not offered).
// The texts are in flash (PROGMEM) and are read with the _P calls.
const char N0[] PROGMEM = "0";
const char N1[] PROGMEM = "1";
const char N2[] PROGMEM = "2";
const char N3[] PROGMEM = "3";
const char N4[] PROGMEM = "4";
const char N5[] PROGMEM = "5";
const char T_LAST[] PROGMEM = "last";
const char T_MAX_UP[] PROGMEM = "max up";
const char T_UP[] PROGMEM = "up";
const char T_CENTER[] PROGMEM = "center";
const char T_DOWN[] PROGMEM = "down";
const char T_MAX_DOWN[] PROGMEM = "max down";
const char T_MAX_LEFT[] PROGMEM = "max left";
const char T_LEFT[] PROGMEM = "left";
const char T_RIGHT[] PROGMEM = "right";
const char T_MAX_RIGHT[] PROGMEM = "max right";
const char T_FULL[] PROGMEM = "full";
const char T_UPPER[] PROGMEM = "upper half";
const char T_LOWER[] PROGMEM = "lower half";
const char T_AUTO[] PROGMEM = "auto";
const char T_LOW[] PROGMEM = "low";
const char T_MIDDLE[] PROGMEM = "middle";
const char T_MEDIUM[] PROGMEM = "medium";
const char T_HIGH[] PROGMEM = "high";
const char T_FOCUS[] PROGMEM = "focus";
const char *const LOUVER_POSITIONS[] PROGMEM = {N0, N1, N2, N3, N4, N5, nullptr};
const char *const LOUVER_V_NAMES[] PROGMEM = {T_LAST, T_MAX_UP, T_UP, T_CENTER, T_DOWN, T_MAX_DOWN, nullptr};
const char *const LOUVER_H_NAMES[] PROGMEM = {T_LAST, T_MAX_LEFT, T_LEFT, T_CENTER, T_RIGHT, T_MAX_RIGHT, nullptr};
const char *const RANGE_V[] PROGMEM = {N1, N2, N3, nullptr};
const char *const RANGE_V_NAMES[] PROGMEM = {T_FULL, T_UPPER, T_LOWER, nullptr};
const char *const RANGE_H[] PROGMEM = {N1, N2, N3, N4, nullptr};
const char *const RANGE_H_NAMES[] PROGMEM = {T_FULL, T_LEFT, T_CENTER, T_RIGHT, nullptr};
// Fan speeds by status step, slowest first (PROTO:119-126).
const char *const FAN_STEPS[] PROGMEM = {N0, N1, N4, N2, N5, N3, nullptr};
const char *const FAN_STEP_NAMES[] PROGMEM = {T_AUTO, T_LOW, T_MIDDLE, T_MEDIUM, T_HIGH, T_FOCUS, nullptr};

// The number of the option that equals v, -1 if v is none of them.
int optionValue(const char *const *options, const char *v) {
  for (size_t i = 0; options[i]; i++)
    if (!strcmp_P(v, options[i])) return atoi(v);
  return -1;
}

class TclProtocol : public AcProtocol {
 public:
  ProtoId id() const override { return PROTO_TCL; }
  const char *name() const override { return NAME; }
  // 9600 baud, 8 data bits, even parity, 1 stop bit (PROTO:25, ACH:29).
  LineSettings line() const override { return LineSettings{9600, 8, 'E', 1}; }

  // Nothing is sent here; the first poll goes out from loop(), so a detector can switch to listen-only first.
  void begin() override {
    running_ = true;
    framesAtBegin_ = rxFrames_;
    rxLen_ = 0;
    waiting_ = false;
    setOnWire_ = false;
    pollNow_ = true;
    heard_ = false;
    fresh_ = false;
    statusKnown_ = false;
    lastError_ = "";
    clearPending();
    failed_ = replaced_ = 0;
    sentKeys_ = 0;
    codesKnown_ = false;
    st_ = TclSettings{};
    display_ = true;            // TCLAC packages/core.yaml:158-164: display on by default
    neutral_ = ClimateState{};
    neutral_.target = NAN;
    neutral_.room = NAN;
    neutral_.outdoor = NAN;
  }

  void end() override {
    running_ = false;
    dropLink();
    waiting_ = false;
  }

  void loop() override {
    if (!running_ || !acUartActive()) return;
    uint32_t now = millis();

    if (heard_ && !linkUp()) dropLink();  // silent for LINK_WINDOW_MS

    // A partial frame that stopped growing is dropped. Only an empty UART buffer counts as silence: bytes that
    // waited out a slow pass do not.
    if (rxLen_ && acUartAvailable() == 0 && now - rxMs_ >= RX_GAP_MS) {
      junk_ += rxLen_;
      rxLen_ = 0;
    }
    while (acUartAvailable() > 0) {
      int c = acUartRead();
      if (c < 0) break;
      rxMs_ = now;
      bridgeForward(static_cast<uint8_t>(c));  // a TCP bridge client sees every byte of the unit
      if (receive(static_cast<uint8_t>(c))) {
        handle(now);
        rxLen_ = 0;
      }
    }

    if (waiting_ && !rxLen_ && now - sentMs_ >= ANSWER_MS) {
      waiting_ = false;
      // An unanswered set frame is sent again; after the last send it is dropped and the polls go on.
      if (setOnWire_) {
        if (setLeft_) {
          if (!listenOnly_) sendSet(now);
        } else {
          setOnWire_ = false;
          failed_ |= sentKeys_ & ~queuedKeys_;  // a newer value that waits is not failed
          lastError_ = PSTR("no answer to the set command");
          pollNow_ = true;
        }
      }
    }

    // Nothing is sent while listening only or without a TX pin, while an answer is due or while a frame is arriving.
    if (listenOnly_ || !acUartCanSend() || waiting_ || rxLen_) return;
    if (fresh_ && hasPending()) {
      startSet(now);
      if (waiting_) return;
    }
    if (pollNow_ || now - pollMs_ >= POLL_MS) {
      uint8_t q[TCL_QUERY_LEN];
      write(q, tclBuildQuery(q), now);
      pollNow_ = false;
      pollMs_ = now;
    }
  }

  // The unit is answering: a valid frame arrived within LINK_WINDOW_MS.
  bool linkUp() const override { return heard_ && millis() - lastFrameMs_ < LINK_WINDOW_MS; }
  const ClimateState &state() const override { return neutral_; }
  bool unitCodes(UnitCodes &out) const override {
    out.known = codesKnown_;
    memcpy(out.bits, codes_, sizeof(codes_));
    return true;
  }
  bool busy() const override { return hasPending() || setOnWire_; }
  KeyMask failedKeys() const override { return failed_; }
  KeyMask replacedKeys() const override { return replaced_ & failed_; }
  void numbered(uint16_t seq) override {
    if (hasPending() && !queuedSeq_) queuedSeq_ = seq;
  }
  uint16_t unfinished() const override {
    return olderSeq(hasPending() ? queuedSeq_ : 0, setOnWire_ ? wireSeq_ : 0);
  }

  // Modes, both swings, turbo and quiet (TCLAC tclac.cpp:360-451), outdoor temperature (PROTO:169). Whole degrees
  // only (TCLAC climate.py:33). These are what the protocol carries; a given unit may lack some of them.
  uint32_t caps() const override {
    return CAP_HEAT | CAP_DRY | CAP_FAN_ONLY | CAP_SWING_V | CAP_SWING_H | CAP_OUTDOOR | CAP_TURBO | CAP_QUIET;
  }

  // 16..31 C in every mode (TCL_TARGET_MIN, TCL_TARGET_MAX in tcl_frame.h).
  void targetRange(ClMode, float &lo, float &hi) const override {
    lo = TCL_TARGET_MIN;
    hi = TCL_TARGET_MAX;
  }

  // Queued field by field, the newest value of a field wins. Refused without a link and a status.
  bool apply(const ClimateCommand &in, String &err) override {
    ClimateCommand c = in;
    c.target = setPointStep(c.target, false);
    if (silenced(err)) return false;
    if (c.mode < -1 || c.mode > CL_FAN) { err = F("bad mode"); return false; }
    if (c.fan < -1 || c.fan > CF_QUIET) { err = F("bad fan"); return false; }
    if (c.swing < -1 || c.swing > CS_BOTH) { err = F("bad swing"); return false; }
    if (!std::isnan(c.target) && !(c.target >= TCL_TARGET_MIN && c.target <= TCL_TARGET_MAX)) {
      err = F("bad target (16..31, whole degrees)");
      return false;
    }
    if (!ready(err)) return false;
    // A unit that is on in a mode this module cannot name would get mode 0 in the set frame.
    const TclSettings &now = expected();
    if (now.power && now.mode < 0 && c.mode == -1 && pending_.mode == -1) { err = F("unit mode unknown"); return false; }
    // The set frame of an off unit carries no fan speed.
    bool on = c.mode != -1 ? c.mode != CL_OFF : planned(now).power;
    if (c.fan != -1 && !on) { err = F("no fan speed while off"); return false; }
    accept(commandKeys(c) & ~keyBit(AK_POWER));
    if (c.mode != -1) pending_.mode = c.mode;
    if (!std::isnan(c.target)) pending_.target = static_cast<int8_t>(c.target);
    if (c.fan != -1) {
      if (pending_.fanStep != -1) replace(keyBit(AK_FAN_STEP));
      pending_.fan = c.fan;
      pending_.fanStep = -1;  // the newer of the two fan settings wins
    }
    if (c.swing != -1) pending_.swing = c.swing;
    // A queued mode off or swing rules out waiting settings at once, whatever the unit's state.
    replace(takeNotSent(pending_.mode != CL_OFF, pending_.swing < 0 || (pending_.swing & CS_VERTICAL),
                        pending_.swing < 0 || (pending_.swing & CS_HORIZONTAL)));
    lastError_ = "";
    return true;
  }

  // Functions of the unit; "{}" until it has reported its status. "last_error" is there while a set command has gone
  // unanswered, or a queued setting was left out of a frame, and no command has been accepted since.
  void extrasJson(String &out) const override {
    if (!statusKnown_) { out = "{}"; return; }
    char buf[320];  // the longest form is under 280 characters
    int n = snprintf_P(buf, sizeof(buf),
                     PSTR("{\"eco\":%s,\"sleep\":%s,\"health\":%s,\"comfort\":%s,\"display\":%s,\"beeper\":%s,"
                     "\"vertical_louver\":%u,\"horizontal_louver\":%u,\"vertical_swing_range\":%u,"
                     "\"horizontal_swing_range\":%u,\"fan_step\":%u"),
                     jsonBool(st_.eco), jsonBool(st_.sleep), jsonBool(st_.health), jsonBool(st_.comfort),
                     jsonBool(st_.display), jsonBool(beeperSetting),
                     static_cast<unsigned>(st_.vaneV & TCL_VANE_POSITION),
                     static_cast<unsigned>(st_.vaneH & TCL_VANE_POSITION),
                     static_cast<unsigned>((st_.vaneV & TCL_VANE_V_RANGE) >> TCL_VANE_RANGE_SHIFT),
                     static_cast<unsigned>((st_.vaneH & TCL_VANE_H_RANGE) >> TCL_VANE_RANGE_SHIFT),
                     static_cast<unsigned>(st_.fanStep));
    if (pgm_read_byte(lastError_)) {
      char why[48];  // the texts are shorter than this
      strncpy_P(why, lastError_, sizeof(why) - 1);
      why[sizeof(why) - 1] = '\0';
      n += snprintf_P(buf + n, sizeof(buf) - n, PSTR(",\"last_error\":\"%s\""), why);
    }
    snprintf_P(buf + n, sizeof(buf) - n, PSTR("}"));
    out = buf;
  }

  // The keys applyExtra() takes.
  bool extraInfo(const char *key, ExtraInfo &out) const override {
    for (const char *k : {"eco", "sleep", "health", "comfort", "display", "beeper"}) {
      if (strcmp(key, k)) continue;
      extraSwitch(out);
      // One source reports it (TCLAC tclac.cpp:349); the status of the first source shows the display off in heat mode.
      if (!strcmp(key, "display"))
        out.help = PSTR("Some TCL units switch to auto when the display is turned off (not confirmed on hardware).");
      return true;
    }
    const char *const *options = nullptr;
    const char *const *labels = nullptr;
    if (!strcmp(key, "vertical_louver")) { options = LOUVER_POSITIONS; labels = LOUVER_V_NAMES; }
    else if (!strcmp(key, "horizontal_louver")) { options = LOUVER_POSITIONS; labels = LOUVER_H_NAMES; }
    else if (!strcmp(key, "vertical_swing_range")) { options = RANGE_V; labels = RANGE_V_NAMES; }
    else if (!strcmp(key, "horizontal_swing_range")) { options = RANGE_H; labels = RANGE_H_NAMES; }
    else if (!strcmp(key, "fan_step")) { options = FAN_STEPS; labels = FAN_STEP_NAMES; }
    else return false;
    out = ExtraInfo{EX_CHOICE, 0, 0, 0, options, labels, "", true, nullptr};
    return true;
  }

  // eco, sleep, health, comfort, display on or off; beeper on or off; the two louver positions, the two swing ranges
  // and the fan step by the values of extraInfo().
  // Needs a unit that is on: switching eco, sleep, health or comfort on, the display either way and the fan step,
  // because the set frame of an off unit carries none of them (TCLAC tclac.cpp:351-364). The louver bytes are sent
  // to an off unit too. A swing range needs the swing of that direction on (PROTO:138). Switching the display off is
  // reported by one source to put the unit into auto mode (TCLAC tclac.cpp:349); this module sends the mode as it is.
  // beeper says whether the unit beeps on the set frames sent from now on; it sends nothing by itself and starts off
  // after a restart.
  bool applyExtra(const String &key, const String &val, String &err) override {
    if (silenced(err)) return false;
    const char *k = key.c_str();
    const char *v = val.c_str();
    int8_t *field = nullptr;
    const char *const *options = nullptr;
    bool needsOn = false;  // refused for an off unit whatever the value
    ApiKey which = AK_BEEPER;
    const bool isBeeper = !strcmp(k, "beeper");
    if (!strcmp(k, "eco")) { field = &pending_.eco; which = AK_ECO; }
    else if (!strcmp(k, "sleep")) { field = &pending_.sleep; which = AK_SLEEP; }
    else if (!strcmp(k, "health")) { field = &pending_.health; which = AK_HEALTH; }
    else if (!strcmp(k, "comfort")) { field = &pending_.comfort; which = AK_COMFORT; }
    else if (!strcmp(k, "display")) { field = &pending_.display; needsOn = true; which = AK_DISPLAY; }
    else if (!strcmp(k, "vertical_louver")) { field = &pending_.posV; options = LOUVER_POSITIONS; which = AK_VERTICAL_LOUVER; }
    else if (!strcmp(k, "horizontal_louver")) { field = &pending_.posH; options = LOUVER_POSITIONS; which = AK_HORIZONTAL_LOUVER; }
    else if (!strcmp(k, "vertical_swing_range")) { field = &pending_.rangeV; options = RANGE_V; which = AK_VERTICAL_SWING_RANGE; }
    else if (!strcmp(k, "horizontal_swing_range")) { field = &pending_.rangeH; options = RANGE_H; which = AK_HORIZONTAL_SWING_RANGE; }
    else if (!strcmp(k, "fan_step")) { field = &pending_.fanStep; options = FAN_STEPS; needsOn = true; which = AK_FAN_STEP; }
    else if (!isBeeper) { err = F("unknown key"); return false; }
    const int value = options ? optionValue(options, v) : parseSwitch(v);
    if (value < 0) { err = F("bad value"); return false; }
    if (!ready(err)) return false;
    if (isBeeper) {
      beeperSetting = value == 1;
      failed_ &= ~keyBit(AK_BEEPER);
      lastError_ = "";
      return true;
    }
    TclSettings next = planned(expected());
    if (!next.power && (needsOn || (!options && value == 1))) { err = F("not allowed while off"); return false; }
    if (next.power && next.mode < 0) { err = F("unit mode unknown"); return false; }
    if (field == &pending_.rangeV && !next.swingV) { err = F("vertical swing is off"); return false; }
    if (field == &pending_.rangeH && !next.swingH) { err = F("horizontal swing is off"); return false; }
    accept(keyBit(which));
    *field = static_cast<int8_t>(value);
    if (field == &pending_.fanStep && pending_.fan != -1) {
      replace(keyBit(AK_FAN));
      pending_.fan = -1;  // the newer of the two fan settings wins
    }
    lastError_ = "";
    return true;
  }

  // The status query; it changes nothing on the unit.
  size_t probe(uint8_t *out, size_t max) const override {
    if (max < TCL_QUERY_LEN) return 0;
    return tclBuildQuery(out);
  }
  bool frameSeen() const override { return rxFrames_ != framesAtBegin_; }

  // Listen-only (detection) and paused (TCP bridge) both mean that nothing is transmitted: the request on the wire and
  // the queued command are dropped, receiving and decoding go on.
  void setListenOnly(bool on) override {
    detecting_ = on;
    updateSilence();
  }
  void setPaused(bool on) override {
    paused_ = on;
    updateSilence();
  }
  uint32_t trafficCount() const override { return rxFrames_ + txFrames_ + junk_; }

 private:
  struct Pending {
    int8_t mode;  // ClMode
    int8_t target;  // degrees C
    int8_t fan;
    int8_t swing;
    int8_t eco, sleep, health, comfort;  // 0 / 1
    int8_t display;                      // 0 / 1
    int8_t posV, posH;                   // louver positions
    int8_t rangeV, rangeH;               // swing ranges
    int8_t fanStep;                      // status fan step
  };                      // -1 = leave, in every setting

  void updateSilence() {
    bool silent = detecting_ || paused_;
    if (silent && !listenOnly_) {
      dropKeys();
      waiting_ = false;
      setOnWire_ = false;
      clearPending();
    } else if (!silent && listenOnly_) {
      pollNow_ = true;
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

  // A command for keys was taken: it is queued, and what failed before for these settings is over.
  void accept(uint32_t keys) {
    failed_ &= ~keys;
    replaced_ &= ~keys;
    queuedKeys_ |= keys;
  }
  // A later command turned these waiting settings off or overwrote them.
  void replace(uint32_t keys) {
    failed_ |= keys;
    replaced_ |= keys;
    queuedKeys_ &= ~keys;
  }
  // Everything queued and the set command on the wire will not be confirmed.
  void dropKeys() { failed_ |= queuedKeys_ | (setOnWire_ ? sentKeys_ : 0); }
  void clearPending() { queuedSeq_ = 0; queuedKeys_ = 0; pending_ = Pending{-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1}; }
  bool hasPending() const {
    return pending_.mode != -1 || pending_.target != -1 || pending_.fan != -1 || pending_.swing != -1 ||
           pending_.eco != -1 || pending_.sleep != -1 || pending_.health != -1 || pending_.comfort != -1 ||
           pending_.display != -1 || pending_.posV != -1 || pending_.posH != -1 || pending_.rangeV != -1 ||
           pending_.rangeH != -1 || pending_.fanStep != -1;
  }

  // Forget the link: no command waits for a unit that is not there.
  void dropLink() {
    heard_ = false;
    fresh_ = false;
    codesKnown_ = false;  // read again with the next status
    dropKeys();
    clearPending();
    if (setOnWire_) waiting_ = false;
    setOnWire_ = false;
  }
  bool ready(String &err) const {
    if (linkUp() && fresh_) return true;
    err = F("no status from the unit");
    return false;
  }

  // What the unit is set to, or is about to be: the set command on the wire, else the last status.
  const TclSettings &expected() const { return setOnWire_ ? sent_ : st_; }

  // The queued fields put on top of from.
  TclSettings planned(const TclSettings &from) const {
    TclSettings n = from;
    if (pending_.mode == CL_OFF) n.power = false;
    else if (pending_.mode != -1) {
      n.power = true;
      n.mode = pending_.mode;
    }
    // An off unit reports the display as off; switching on restores what it showed when it was last on
    // (TCLAC tclac.cpp:185-189).
    if (!from.power && n.power) n.display = display_;
    if (pending_.target != -1) n.target = pending_.target;
    if (pending_.fan != -1) {
      n.turbo = pending_.fan == CF_TURBO;
      n.quiet = pending_.fan == CF_QUIET;
      // Status fan steps (PROTO:119-126).
      n.fanStep = pending_.fan == CF_LOW ? 1 : pending_.fan == CF_MEDIUM ? 2 : pending_.fan == CF_HIGH ? 5 : 0;
    }
    if (pending_.swing != -1) {
      n.swingV = pending_.swing == CS_VERTICAL || pending_.swing == CS_BOTH;
      n.swingH = pending_.swing == CS_HORIZONTAL || pending_.swing == CS_BOTH;
      // A swing that is switched off loses its range and keeps its fixed position (PROTO:132-138).
      if (!n.swingV) n.vaneV &= static_cast<uint8_t>(~0x18);
      if (!n.swingH) n.vaneH &= static_cast<uint8_t>(~0x38);
    }
    if (pending_.eco != -1) n.eco = pending_.eco == 1;
    if (pending_.sleep != -1) n.sleep = pending_.sleep == 1;
    if (pending_.health != -1) n.health = pending_.health == 1;
    if (pending_.comfort != -1) n.comfort = pending_.comfort == 1;
    if (pending_.display != -1) n.display = pending_.display == 1;
    // A range queued before its swing was switched off again is dropped.
    if (pending_.rangeV != -1 && n.swingV)
      n.vaneV = static_cast<uint8_t>((n.vaneV & ~TCL_VANE_V_RANGE) | (pending_.rangeV << TCL_VANE_RANGE_SHIFT));
    if (pending_.rangeH != -1 && n.swingH)
      n.vaneH = static_cast<uint8_t>((n.vaneH & ~TCL_VANE_H_RANGE) | (pending_.rangeH << TCL_VANE_RANGE_SHIFT));
    if (pending_.posV != -1) n.vaneV = static_cast<uint8_t>((n.vaneV & ~TCL_VANE_POSITION) | pending_.posV);
    if (pending_.posH != -1) n.vaneH = static_cast<uint8_t>((n.vaneH & ~TCL_VANE_POSITION) | pending_.posH);
    if (pending_.fanStep != -1) {
      n.turbo = n.quiet = false;  // either one sends the fan speed as auto (tcl_frame.cpp)
      n.fanStep = static_cast<uint8_t>(pending_.fanStep);
    }
    n.beeper = beeperSetting;
    return n;
  }

  // Why something queued is not in the frame that want makes (the frame of an off unit carries no fan speed, display,
  // eco, sleep, health or comfort; a swing range needs its swing), nullptr if everything is.
  const char *notSent(const TclSettings &want) const {
    if (!want.power) {
      if (pending_.fan != -1) return PSTR("fan speed not sent, unit off");
      if (pending_.fanStep != -1) return PSTR("fan_step not sent, unit off");
      if (pending_.display != -1) return PSTR("display not sent, unit off");
      if (pending_.eco == 1) return PSTR("eco not sent, unit off");
      if (pending_.sleep == 1) return PSTR("sleep not sent, unit off");
      if (pending_.health == 1) return PSTR("health not sent, unit off");
      if (pending_.comfort == 1) return PSTR("comfort not sent, unit off");
    }
    if (pending_.rangeV != -1 && !want.swingV) return PSTR("vertical_swing_range not sent");
    if (pending_.rangeH != -1 && !want.swingH) return PSTR("horizontal_swing_range not sent");
    return nullptr;
  }

  // Takes out of the queue every setting that a frame with this power state and these swing directions does not carry,
  // by the rules of notSent() above, and returns their keys; a fan step or fan speed that a newer one replaced was
  // counted when it was replaced.
  uint32_t takeNotSent(bool power, bool swingV, bool swingH) {
    uint32_t k = 0;
    auto take = [&k](int8_t &field, ApiKey key) {
      if (field == -1) return;
      field = -1;
      k |= keyBit(key);
    };
    if (!power) {
      take(pending_.fan, AK_FAN);
      take(pending_.fanStep, AK_FAN_STEP);
      take(pending_.display, AK_DISPLAY);
      if (pending_.eco == 1) take(pending_.eco, AK_ECO);
      if (pending_.sleep == 1) take(pending_.sleep, AK_SLEEP);
      if (pending_.health == 1) take(pending_.health, AK_HEALTH);
      if (pending_.comfort == 1) take(pending_.comfort, AK_COMFORT);
    }
    if (!swingV) take(pending_.rangeV, AK_VERTICAL_SWING_RANGE);
    if (!swingH) take(pending_.rangeH, AK_HORIZONTAL_SWING_RANGE);
    return k;
  }

  // The queued command as one set frame built on the last status.
  void startSet(uint32_t now) {
    TclSettings want = planned(st_);
    // Said here, when the frame is made: the commands of one request can no longer clear it.
    if (const char *why = notSent(want)) lastError_ = why;
    const uint32_t lost = takeNotSent(want.power, want.swingV, want.swingH);
    failed_ |= lost;
    const uint32_t keys = queuedKeys_ & ~lost;
    wireSeq_ = queuedSeq_;
    clearPending();
    // The unit's mode may have changed to one outside the list since the command was taken.
    if (want.power && want.mode < 0) {
      failed_ |= keys;
      lastError_ = PSTR("command dropped, unit mode unknown");
      return;
    }
    tclBuildSet(want, wire_);
    // Nothing to send if the frame equals the one the unit's present settings would give.
    uint8_t have[TCL_SET_LEN];
    TclSettings present = st_;
    present.beeper = want.beeper;  // the beeper bit alone is no change of a setting
    tclBuildSet(present, have);
    if (!memcmp(wire_, have, TCL_SET_LEN)) return;
    sent_ = want;
    sentKeys_ = keys;
    setOnWire_ = true;
    setLeft_ = SET_SENDS;
    sendSet(now);
  }

  void sendSet(uint32_t now) {
    setLeft_--;
    write(wire_, TCL_SET_LEN, now);
  }

  // Every request waits for its answer.
  void write(const uint8_t *f, size_t n, uint32_t now) {
    acUartWrite(f, n);
    txFrames_++;
    waiting_ = true;
    sentMs_ = now;
  }

  // One byte into the receiver; true when rx_ holds a valid frame. A wrong start, direction or length byte drops
  // what was collected.
  bool receive(uint8_t b) {
    static const uint8_t HEAD[3] = {TCL_START, 0x01, 0x00};
    if (rxLen_ < sizeof(HEAD) && b != HEAD[rxLen_]) {
      junk_ += rxLen_;
      rxLen_ = 0;
      if (b != TCL_START) {
        junk_++;
        return false;
      }
    }
    rx_[rxLen_++] = b;
    if (rxLen_ <= TCL_OFS_LEN) return false;
    uint8_t len = rx_[TCL_OFS_LEN];
    if (len == TCL_LEN_STATUS_61 || len == TCL_LEN_STATUS_65 || len == TCL_LEN_STATUS_68) {
      if (rxLen_ < static_cast<size_t>(len) + TCL_HEADER + 1) return false;
      if (tclFrameValid(rx_, rxLen_)) return true;
    }
    junk_ += rxLen_;
    rxLen_ = 0;
    return false;
  }

  // A valid frame in rx_.
  void handle(uint32_t now) {
    rxFrames_++;
    heard_ = true;
    lastFrameMs_ = now;
    TclSettings s;
    float room, outdoor;
    if (!tclParseStatus(rx_, rxLen_, s, room, outdoor, codes_)) return;
    codesKnown_ = true;
    st_ = s;
    if (s.power) display_ = s.display;
    statusKnown_ = true;
    fresh_ = true;
    tclDecodeStatus(st_, room, outdoor, neutral_);
    neutral_.ms = now;
    // A status is the answer to whatever is on the wire (PROTO:152).
    waiting_ = false;
    setOnWire_ = false;
  }

  bool running_ = false;
  bool listenOnly_ = false;  // nothing is transmitted: detecting_ or paused_
  bool detecting_ = false;   // set by setListenOnly()
  bool paused_ = false;      // set by setPaused()
  uint8_t rx_[TCL_FRAME_MAX];
  size_t rxLen_ = 0;
  uint32_t rxMs_ = 0;       // millis() of the last byte received
  uint8_t wire_[TCL_SET_LEN];
  bool waiting_ = false;    // a request is out and its answer is due
  uint32_t sentMs_ = 0;
  bool setOnWire_ = false;  // a set command is under way
  uint8_t setLeft_ = 0;     // sends it has left
  TclSettings sent_ = {};   // what it asks for
  bool pollNow_ = false;
  uint32_t pollMs_ = 0;
  bool heard_ = false;      // a valid frame since the link was last dropped
  uint32_t lastFrameMs_ = 0;
  bool fresh_ = false;      // a status since the link was last dropped
  bool statusKnown_ = false;  // a status since begin()
  TclSettings st_ = {};
  bool display_ = true;     // the display bit of the last status of a running unit
  uint8_t codes_[sizeof(UnitCodes::bits)] = {};  // the code flags of the last status
  bool codesKnown_ = false;                      // a status since the link was last dropped or begin()
  Pending pending_ = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
  uint32_t failed_ = 0;      // failedKeys()
  uint32_t replaced_ = 0;    // replacedKeys()
  uint32_t queuedKeys_ = 0;  // the keys of what is queued
  uint32_t sentKeys_ = 0;    // the keys of the set command on the wire
  uint16_t queuedSeq_ = 0, wireSeq_ = 0;  // the oldest command number (numbered()) queued and on the wire
  const char *lastError_ = "";
  ClimateState neutral_ = {};
  uint32_t rxFrames_ = 0, txFrames_ = 0, junk_ = 0;
  uint32_t framesAtBegin_ = 0;
};

AcProtocol *create() { return new (std::nothrow) TclProtocol; }

// The heap model counts the running module's block (tls_budget.h).
#ifdef ARDUINO_ARCH_ESP8266
static_assert(sizeof(TclProtocol) + 8 <= tlsbudget::MODULE_HEAP, "tls_budget.h counts a smaller protocol module");
#endif

}  // namespace

const ProtoModule tclModule = {PROTO_TCL, NAME, create};
