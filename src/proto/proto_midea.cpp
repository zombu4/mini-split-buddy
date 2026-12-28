// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// proto_midea.cpp - link driver of the Midea UART protocol. The dongle speaks first: it polls the status, asks once
// for the capabilities, sends set frames, answers the unit's network query and sends a network notify every 2 minutes.
// The behaviour follows the appliance code of dudanov/MideaUART (MIT license), cited as file:line of that repository:
//   src/Appliance/ApplianceBase.cpp, include/Appliance/ApplianceBase.h        request queue, timing, network frames
//   src/Appliance/AirConditioner/AirConditioner.cpp                           status poll, set logic, presets
//   include/Helpers/Helpers.h:25                                              Optional::hasUpdate: "field changed"
#include "proto_midea.h"
#include "midea_frame.h"
#include "../acuart.h"
#include "../bridge.h"
#include <ESP8266WiFi.h>
#include <cmath>
#include <initializer_list>
#include <string.h>
#include <strings.h>

namespace {

// Timing and retries (include/Appliance/ApplianceBase.h:150-155): at least 1000 ms between frames sent, 2000 ms to
// wait for an answer, 3 sends of a request in all.
const uint32_t PERIOD_MS = 1000;
const uint32_t TIMEOUT_MS = 2000;
const uint8_t ATTEMPTS = 3;
// Network notify period (src/Appliance/ApplianceBase.cpp:54-58): every 2 minutes, the first one at start (:59).
const uint32_t NOTIFY_MS = 2UL * 60UL * 1000UL;
// The link is up while the last valid frame is younger than this: longer than one request with all its sends
// (3 x 2000 ms) plus the 1000 ms period, and the same window as the AUX engine (LINK_TIMEOUT_MS in acaux.cpp).
const uint32_t LINK_WINDOW_MS = 10000;
// A partial frame is dropped when the line stays silent this long. One byte takes about 1.04 ms at 9600 8N1, so
// this is close to 100 byte times; a whole 36-byte set reply takes under 40 ms.
const uint32_t RX_GAP_MS = 100;
// A frame identical to the one sent less than this long ago is taken as its echo. It covers the frame's time on the
// wire (36 bytes: under 40 ms) and a slow pass of loop(); no second frame goes out inside PERIOD_MS.
const uint32_t ECHO_MS = 500;
// Set point range in C while the unit has reported none. TARGET_FLOOR is the lowest set point ever accepted, also
// against a lower reported minimum (owner's rule: nothing below 16). 30 is the source's default maximum
// (include/Appliance/AirConditioner/Capabilities.h:96-98). TARGET_CEILING is the highest value the set frame can
// carry: degrees - 12 in five bits plus the half bit (src/Appliance/AirConditioner/StatusData.cpp:21, 25).
const float TARGET_FLOOR = 16.0f;
const float TARGET_DEFAULT_MAX = 30.0f;
const float TARGET_CEILING = 43.5f;

uint32_t unknownFields = 0;  // see mideaUnknownFields()

// One queued request: frame type and data (with its CRC-8). The frame around it is built when it is sent, with the
// protocol byte of the last frame received (src/Appliance/ApplianceBase.cpp:70, 219-222).
struct Request {
  uint8_t type;
  uint8_t n;
  uint8_t data[25];   // the longest data is the set data, 24 bytes + CRC-8
  bool reply;         // wait for an answer (requests with onData in the source, ApplianceBase.cpp:85-90)
  bool endsControl;   // its end, answered or not, finishes a set command (AirConditioner.cpp:110-117)
  bool capabilities;  // the capability request: answered by a B5 reply, not by a status (AirConditioner.cpp:153-155)
};

// The modes each preset works in, one bit per MideaMode, indexed by MideaPreset
// (src/Appliance/AirConditioner/AirConditioner.cpp:22-39).
constexpr uint8_t modeBit(MideaMode m) { return static_cast<uint8_t>(1u << m); }
const uint8_t PRESET_MODES[] = {
    0xFF,                                                              // none: every mode, off included
    modeBit(MM_AUTO) | modeBit(MM_COOL) | modeBit(MM_HEAT),            // sleep
    modeBit(MM_COOL) | modeBit(MM_HEAT),                               // turbo
    modeBit(MM_COOL),                                                  // eco
    modeBit(MM_HEAT),                                                  // freeze protection
};
bool presetAllowed(uint8_t mode, uint8_t preset) {
  return preset < sizeof(PRESET_MODES) && mode < 8 && (PRESET_MODES[preset] & (1u << mode));
}

// Neutral -> raw values (include/Appliance/AirConditioner/StatusData.h:10-51).
uint8_t rawMode(int8_t m) {
  switch (m) {
    case CL_AUTO: return MM_AUTO;
    case CL_COOL: return MM_COOL;
    case CL_DRY: return MM_DRY;
    case CL_HEAT: return MM_HEAT;
    case CL_FAN: return MM_FAN_ONLY;
    default: return MM_OFF;
  }
}
uint8_t rawFan(int8_t f) {
  switch (f) {
    case CF_LOW: return MIDEA_FAN_LOW;
    case CF_MEDIUM: return MIDEA_FAN_MEDIUM;
    case CF_HIGH: return MIDEA_FAN_HIGH;
    case CF_TURBO: return MIDEA_FAN_TURBO;
    case CF_QUIET: return MIDEA_FAN_SILENT;
    default: return MIDEA_FAN_AUTO;
  }
}
uint8_t rawSwing(int8_t s) {
  switch (s) {
    case CS_VERTICAL: return MIDEA_SWING_VERTICAL;
    case CS_HORIZONTAL: return MIDEA_SWING_HORIZONTAL;
    case CS_BOTH: return MIDEA_SWING_BOTH;
    default: return MIDEA_SWING_OFF;
  }
}

// "1/on/true/yes" -> 1, "0/off/false/no" -> 0, anything else -> -1.
int parseSwitch(const char *v) {
  if (!strcasecmp(v, "1") || !strcasecmp(v, "on") || !strcasecmp(v, "true") || !strcasecmp(v, "yes")) return 1;
  if (!strcasecmp(v, "0") || !strcasecmp(v, "off") || !strcasecmp(v, "false") || !strcasecmp(v, "no")) return 0;
  return -1;
}

const char *jsonBool(bool b) { return b ? "true" : "false"; }

class MideaProtocol : public AcProtocol {
 public:
  ProtoId id() const override { return PROTO_MIDEA; }
  const char *name() const override { return "Midea"; }
  // 9600 baud 8N1 (README.md:19, 71).
  LineSettings line() const override { return LineSettings{9600, 8, 'N', 1}; }

  // Nothing is sent here; the first frames go out from loop(), so a detector can switch to listen-only first.
  void begin() override {
    running_ = true;
    framesAtBegin_ = rxFrames_;
    acFrames_ = 0;
    rxLen_ = 0;
    echoLen_ = 0;
    proto_ = 0;                // ApplianceBase.h:140: 0 until the unit has sent a frame
    qLen_ = 0;
    waiting_ = false;
    busy_ = false;
    sendControl_ = false;
    notifyDue_ = true;         // ApplianceBase.cpp:58-59: a notify at start
    heard_ = false;
    fresh_ = false;
    statusKnown_ = false;
    lastPreset_ = MP_NONE;     // AirConditioner.h:59
    capsAsked_ = false;
    capsAnswered_ = false;
    capsSecondSent_ = false;
    capsFollowed_ = false;
    caps_ = MideaCaps{};
    lastError_[0] = '\0';
    clearPending();
    neutral_ = ClimateState{};
    neutral_.target = NAN;
    neutral_.room = NAN;
    neutral_.outdoor = NAN;
  }

  void end() override {
    running_ = false;
    qLen_ = 0;
    waiting_ = false;
    sendControl_ = false;
    dropLink();
  }

  // One pass in the order of ApplianceBase::loop (src/Appliance/ApplianceBase.cpp:63-91): timers, receive, send.
  void loop() override {
    if (!running_ || !acUartActive()) return;
    uint32_t now = millis();

    if (heard_ && !linkUp()) dropLink();  // silent for LINK_WINDOW_MS

    // Period timer (ApplianceBase.cpp:223-228): sending is allowed again 1000 ms after the last frame.
    if (busy_ && now - sentMs_ >= PERIOD_MS) busy_ = false;
    // Response timer (ApplianceBase.cpp:196-210): resend after 2000 ms, give up after the third send.
    if (waiting_ && now - reqMs_ >= TIMEOUT_MS) {
      if (--remain_ == 0) {
        // A unit that does not answer the capability request keeps the default range and stays linked
        // (AirConditioner.cpp:167-171). Any other request without an answer means the link is gone; that also ends a
        // set command, as its onError does (:114-117).
        if (!req_.capabilities) dropLink();
        waiting_ = false;
      } else {
        // A resend repeats the first request, so its "more" reply gets the follow-up again (AirConditioner.cpp:156-159).
        if (req_.capabilities) capsSecondSent_ = false;
        sendRequest(now);
        reqMs_ = now;
      }
    }
    // Network timer (ApplianceBase.cpp:54-59): queue a notify; it expects no answer (ApplianceBase.cpp:90, 187-189).
    if (!listenOnly_ && acUartCanSend() && (notifyDue_ || now - notifyMs_ >= NOTIFY_MS)) {
      Request r;
      buildNetwork(r, MIDEA_T_NETWORK_NOTIFY);
      if (pushBack(r)) {
        notifyDue_ = false;
        notifyMs_ = now;
      }
    }

    // A partial frame that stopped growing is dropped, so that a stray AA with a large length byte cannot swallow
    // the replies after it. Only an empty UART buffer counts as silence: bytes that waited out a slow pass do not.
    if (rxLen_ && acUartAvailable() == 0 && now - rxMs_ >= RX_GAP_MS) {
      junk_ += rxLen_;
      rxLen_ = 0;
    }

    // Receive (ApplianceBase.cpp:69-74).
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

    if (listenOnly_ || !acUartCanSend() || busy_ || waiting_) return;  // ApplianceBase.cpp:75-76
    buildControl();
    if (qLen_ == 0) {
      // m_onIdle -> m_getStatus (AirConditioner.h:25, AirConditioner.cpp:175-182); sent on the next pass.
      Request r;
      uint8_t f[MIDEA_FRAME_MAX];
      size_t n = mideaBuildQuery(f, msgId_++, 0);  // FrameData.h:32: the id grows by one per query
      fromFrame(r, f, n, true, false);
      pushBack(r);
      return;
    }
    // ApplianceBase.cpp:81-90: send the next request; wait for its answer if it has one.
    req_ = queue_[0];
    popFront();
    sendRequest(now);
    if (req_.reply) {
      waiting_ = true;
      remain_ = ATTEMPTS;
      reqMs_ = now;
    }
  }

  // The unit is answering: a valid frame arrived within LINK_WINDOW_MS and no request has been given up since.
  bool linkUp() const override { return heard_ && millis() - lastFrameMs_ < LINK_WINDOW_MS; }
  const ClimateState &state() const override { return neutral_; }

  // Modes (StatusData.h:10-23), 0.5 degree set points (StatusData.cpp:13-14, 18-26), vertical and horizontal swing
  // (StatusData.h:42-51), outdoor temperature (StatusData.cpp:37), turbo and silent fan (StatusData.h:28-38). These are
  // what the protocol carries; a given unit may lack some of them. No CAP_SELF_CLEAN: a unit can report an active
  // clean function (Capabilities.cpp:17, 96-97), but the sources hold no command that starts it.
  uint32_t caps() const override {
    return CAP_HEAT | CAP_DRY | CAP_FAN_ONLY | CAP_SWING_V | CAP_SWING_H | CAP_HALF_DEG | CAP_OUTDOOR | CAP_TURBO |
           CAP_QUIET;
  }

  // A status carries the mode bits and the power bit apart: the mode reads as off only because the power bit is
  // clear (src/Appliance/AirConditioner/StatusData.cpp:40). -1 if the bits name no mode.
  int8_t storedMode() const override {
    if (!statusKnown_) return -1;
    switch (st_.mode) {
      case MM_AUTO: return CL_AUTO;
      case MM_COOL: return CL_COOL;
      case MM_DRY: return CL_DRY;
      case MM_HEAT: return CL_HEAT;
      case MM_FAN_ONLY: return CL_FAN;
      default: return -1;
    }
  }

  // The unit's reported limits for the mode, else the default range (rangeFor() below). CL_OFF is MM_OFF, which
  // has no limits of its own.
  void targetRange(ClMode m, float &lo, float &hi) const override {
    MideaRange r = rangeFor(rawMode(m));
    lo = r.min;
    hi = r.max;
  }

  // Queued field by field, the newest value of a field wins; a set frame is built when no earlier set command is still
  // on the wire. Refused without a link and a status, so that no command waits for a unit that is not there.
  bool apply(const ClimateCommand &c, String &err) override {
    if (silenced(err)) return false;
    if (c.mode < -1 || c.mode > CL_FAN) { err = F("bad mode"); return false; }
    if (c.fan < -1 || c.fan > CF_QUIET) { err = F("bad fan"); return false; }
    if (c.swing < -1 || c.swing > CS_BOTH) { err = F("bad swing"); return false; }
    if (!ready(err)) return false;
    // The set point the unit would get has to fit the mode it would get it in: both from this command, else queued
    // earlier, and for the mode else what the unit is set to.
    float target = std::isnan(c.target) ? pending_.target : c.target;
    if ((!std::isnan(c.target) || c.mode != -1) && !std::isnan(target)) {
      int8_t m = c.mode != -1 ? c.mode : pending_.mode;
      MideaRange r = rangeFor(m != -1 ? rawMode(m) : expected().mode);
      if (!inRange(target, r)) {
        char buf[40];
        snprintf(buf, sizeof(buf), "bad target (%.1f..%.1f)", r.min, r.max);
        err = buf;
        return false;
      }
    }
    const Pending before = pending_;
    if (c.mode != -1) pending_.mode = c.mode;
    if (!std::isnan(c.target)) pending_.target = c.target;
    if (c.fan != -1) pending_.fan = c.fan;
    if (c.swing != -1) pending_.swing = c.swing;
    // What buildControl() would leave out of the set frame is refused here: fan and swing of a unit that is off, and
    // any fan speed but auto in auto mode or with a preset.
    const Setting next = planned(expected());
    const char *why = nullptr;
    if (next.mode == MM_OFF) {
      if (c.fan != -1) why = PSTR("no fan speed while off");
      else if (c.swing != -1) why = PSTR("no swing while off");
    } else if (c.fan != -1 && c.fan != CF_AUTO) {
      if (next.mode == MM_AUTO) why = PSTR("fan stays auto in auto mode");
      else if (next.preset != MP_NONE) why = PSTR("fan stays auto with eco, turbo, sleep or freeze protection");
    }
    if (why) {
      pending_ = before;
      err = FPSTR(why);
      return false;
    }
    lastError_[0] = '\0';
    return true;
  }

  // Presets of the source shown as switches (StatusData.cpp:62-72), the unit's Fahrenheit display (StatusData.h:115)
  // and the beeper choice of this module; "{}" until the unit has reported its status. The unit reports no beeper
  // state (StatusData.h:110-113 only sets it): "beeper" is what the next set frames will carry.
  // "last_error" is there while an accepted set point has been dropped and no command has been accepted since.
  void extrasJson(String &out) const override {
    if (!statusKnown_) { out = "{}"; return; }
    char buf[224];  // the longest form is under 190 characters
    int n = snprintf_P(buf, sizeof(buf),
                     PSTR("{\"eco\":%s,\"turbo\":%s,\"sleep\":%s,\"freeze_protection\":%s,\"fahrenheit\":%s,"
                          "\"beeper\":%s"),
                     jsonBool(st_.preset == MP_ECO), jsonBool(st_.preset == MP_TURBO), jsonBool(st_.preset == MP_SLEEP),
                     jsonBool(st_.preset == MP_FREEZE_PROTECTION), jsonBool(fahrenheit()), jsonBool(beeper_));
    if (lastError_[0]) n += snprintf_P(buf + n, sizeof(buf) - n, PSTR(",\"last_error\":\"%s\""), lastError_);
    snprintf_P(buf + n, sizeof(buf) - n, PSTR("}"));
    out = buf;
  }

  // The keys applyExtra() takes, all on / off. Whether the mode allows a preset is judged when it is set.
  bool extraInfo(const char *key, ExtraInfo &out) const override {
    for (const char *k : {"eco", "turbo", "sleep", "freeze_protection", "fahrenheit", "beeper"}) {
      if (strcmp(key, k)) continue;
      extraSwitch(out);
      if (!strcmp(key, "fahrenheit"))  // StatusData.h:116 has the setter; AirConditioner.cpp never calls it
        out.help = PSTR("Not tried on hardware: the bit is from the protocol header, the reference control code never "
                        "writes it.");
      return true;
    }
    return false;
  }

  // eco / turbo / sleep / freeze_protection on or off. On selects that preset (presets are exclusive,
  // StatusData.cpp:74-97) if the mode allows it (AirConditioner.cpp:22-39; freeze protection: heat only); off clears
  // it if it is the selected one. fahrenheit switches the unit's Fahrenheit display (StatusData.h:116). beeper says
  // whether the unit beeps on the set frames sent from now on (StatusData.h:110-113); it sends nothing by itself and
  // starts off after a restart.
  bool applyExtra(const String &key, const String &val, String &err) override {
    if (silenced(err)) return false;
    const char *k = key.c_str();
    uint8_t p = MP_NONE;
    const bool isFahrenheit = !strcmp(k, "fahrenheit");
    const bool isBeeper = !strcmp(k, "beeper");
    if (!strcmp(k, "eco")) p = MP_ECO;
    else if (!strcmp(k, "turbo")) p = MP_TURBO;
    else if (!strcmp(k, "sleep")) p = MP_SLEEP;
    else if (!strcmp(k, "freeze_protection")) p = MP_FREEZE_PROTECTION;
    else if (!isFahrenheit && !isBeeper) { err = F("unknown key"); return false; }
    int on = parseSwitch(val.c_str());
    if (on < 0) { err = F("bad value"); return false; }
    if (!ready(err)) return false;
    if (isFahrenheit || isBeeper) {
      if (isBeeper) beeper_ = on == 1;
      else pending_.fahrenheit = static_cast<int8_t>(on);
      lastError_[0] = '\0';
      return true;
    }
    // Judged on the settings the unit will have once everything sent and queued has taken effect.
    Setting next = planned(expected());
    if (on) {
      if (!presetAllowed(next.mode, p)) { err = F("not allowed in this mode"); return false; }
      // The presets exclude each other: a queued other one is never sent.
      if (pending_.preset > MP_NONE && pending_.preset != p) pending_.dropped = presetNotSent(pending_.preset);
      pending_.preset = p;
    } else if (next.preset == p || pending_.preset == p) {
      pending_.preset = MP_NONE;
    }
    lastError_[0] = '\0';
    return true;
  }

  // The status query with message id 0, the id of the source's first query (FrameData.cpp:15, StatusData.h:144).
  size_t probe(uint8_t *out, size_t max) const override {
    if (max < 34) return 0;
    return mideaBuildQuery(out, 0, 0);
  }
  bool frameSeen() const override { return rxFrames_ != framesAtBegin_; }
  void probeSent(const uint8_t *f, size_t n) override { noteSent(f, n); }

  // A detection match counts only frames that carry the air conditioner appliance type, byte 2 = 0xAC
  // (include/Appliance/ApplianceBase.h:14, include/Frame/Frame.h:39).
  uint32_t matchCount() const override { return acFrames_; }

  // Listen-only (detection) and paused (TCP bridge) both mean that nothing is transmitted: the request on the wire and
  // the queue are dropped, receiving and decoding go on.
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
  // Mode and preset, the two settings whose rules depend on each other.
  struct Setting {
    uint8_t mode;    // MideaMode, MM_OFF while the unit is off
    uint8_t preset;  // MideaPreset
  };

  struct Pending {
    int8_t mode;
    float target;
    int8_t fan;
    int8_t swing;
    int8_t preset;  // MideaPreset, -1 = leave
    int8_t fahrenheit;  // 0 / 1, -1 = leave
    const char *dropped;  // in flash: the queued preset a newer one replaced, nullptr for none
  };

  // In flash: what last_error says about a queued preset that is not sent.
  static const char *presetNotSent(int8_t preset) {
    switch (preset) {
      case MP_SLEEP: return PSTR("sleep not sent");
      case MP_TURBO: return PSTR("turbo not sent");
      case MP_ECO: return PSTR("eco not sent");
      default: return PSTR("freeze_protection not sent");
    }
  }

  // The Fahrenheit display bit of the last status.
  bool fahrenheit() const { return (st_.raw[MIDEA_RAW_FAHRENHEIT_AT] & MIDEA_RAW_FAHRENHEIT_BIT) != 0; }

  void updateSilence() {
    bool silent = detecting_ || paused_;
    if (silent && !listenOnly_) {
      qLen_ = 0;
      waiting_ = false;
      sendControl_ = false;
      clearPending();
      forgetUnansweredCapabilities();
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

  // Remember a frame written to the line, and tell whether rx_ is that frame coming back: with TX looped to RX the
  // module's own queries would count as the unit's.
  void noteSent(const uint8_t *f, size_t n) {
    echoLen_ = n <= sizeof(echo_) ? n : 0;
    memcpy(echo_, f, echoLen_);
    echoMs_ = millis();
  }
  bool isEcho() const {
    return rxLen_ == echoLen_ && millis() - echoMs_ < ECHO_MS && !memcmp(rx_, echo_, rxLen_);
  }

  void clearPending() { pending_ = Pending{-1, NAN, -1, -1, -1, -1, nullptr}; }
  bool hasPending() const {
    return pending_.mode != -1 || !std::isnan(pending_.target) || pending_.fan != -1 || pending_.swing != -1 ||
           pending_.preset != -1 || pending_.fahrenheit != -1;
  }
  uint8_t currentMode() const { return st_.power ? st_.mode : static_cast<uint8_t>(MM_OFF); }  // StatusData.cpp:40

  void dropLink() {
    heard_ = false;
    fresh_ = false;
    clearPending();
    abandonSet();
    forgetUnansweredCapabilities();
  }
  // A capability request that has had no complete answer leaves the queue and is asked again after the next status.
  // What was already reported stays.
  void forgetUnansweredCapabilities() {
    if (capsAnswered_) return;
    size_t kept = 0;
    for (size_t i = 0; i < qLen_; i++) {
      if (!queue_[i].capabilities) queue_[kept++] = queue_[i];
    }
    qLen_ = kept;
    if (waiting_ && req_.capabilities) waiting_ = false;
    capsAsked_ = false;
  }

  // Queue the capability request, once. The source queues it at setup, ahead of its first status query
  // (AirConditioner.cpp:11-13); here it waits for the first status, so that only a unit known to answer is asked.
  void askCapabilities() {
    if (capsAsked_ || listenOnly_) return;
    Request r;
    uint8_t f[MIDEA_FRAME_MAX];
    fromFrame(r, f, mideaBuildCapabilityQuery(f, false), true, false);
    r.capabilities = true;
    if (!pushBack(r)) return;
    capsAsked_ = true;
    capsSecondSent_ = false;
    capsFollowed_ = false;
  }

  // The reply to the capability request on the wire; false if rx_ holds something else. When the unit has more, the
  // follow-up goes out at once and the wait starts over; a resend after that repeats the first request
  // (AirConditioner.cpp:156-160, ApplianceBase.cpp:101-104), and its "more" reply is followed up again. The source
  // gives the request all its sends back with every follow-up (ApplianceBase.cpp:101-103). This module does so for the
  // first one only, so that a follow-up that is always lost ends the request and the status polls go on.
  // A first reply that comes after the resend is followed up, and the reply to the resend then arrives while that
  // follow-up is open: the same bytes again are not the follow-up's answer and leave the wait running.
  bool takeCapabilities(uint32_t now) {
    if (ownCapabilityQuery()) return false;  // TX wired back to RX: the query is not its own answer
    bool more = false;
    if (!mideaParseCapabilities(rx_, rxLen_, caps_, more)) return false;
    if (more && !capsSecondSent_) {
      memcpy(capsMore_, rx_, rxLen_);
      capsMoreLen_ = rxLen_;
      uint8_t f[MIDEA_FRAME_MAX];
      send(f, mideaBuildCapabilityQuery(f, true, proto_), now);
      capsSecondSent_ = true;
      if (!capsFollowed_) remain_ = ATTEMPTS;
      capsFollowed_ = true;
      reqMs_ = now;
    } else if (!more || rxLen_ != capsMoreLen_ || memcmp(rx_, capsMore_, rxLen_) != 0) {
      capsAnswered_ = true;
      waiting_ = false;
    }
    return true;
  }

  // True if rx_ holds one of the two capability queries exactly as this module sends them.
  bool ownCapabilityQuery() const {
    uint8_t f[MIDEA_FRAME_MAX];
    for (int second = 0; second < 2; second++) {
      size_t n = mideaBuildCapabilityQuery(f, second != 0, rx_[MIDEA_OFS_PROTOCOL]);
      if (n == rxLen_ && !memcmp(f, rx_, n)) return true;
    }
    return false;
  }

  // The set points taken in a mode (MideaMode). The unit reports limits for cool, auto and heat
  // (Capabilities.cpp:250-257); dry, fan only and off have none of their own and take the widest span of the pairs
  // that are usable. The default range stands in where there is no usable pair.
  MideaRange rangeFor(uint8_t mode) const {
    const MideaRange unreported{TARGET_FLOOR, TARGET_DEFAULT_MAX};
    if (!caps_.temperatures) return unreported;
    MideaRange r;
    if (mode == MM_COOL) return usable(caps_.cool, r) ? r : unreported;
    if (mode == MM_AUTO) return usable(caps_.autom, r) ? r : unreported;
    if (mode == MM_HEAT) return usable(caps_.heat, r) ? r : unreported;
    const MideaRange pairs[] = {caps_.cool, caps_.autom, caps_.heat};
    MideaRange all = unreported;
    bool any = false;
    for (const MideaRange &pair : pairs) {
      if (!usable(pair, r)) continue;
      all = any ? MideaRange{fminf(all.min, r.min), fmaxf(all.max, r.max)} : r;
      any = true;
    }
    return all;
  }
  // A reported pair as the range to accept, never below TARGET_FLOOR; false for a pair that is empty or that the set
  // frame cannot carry.
  static bool usable(const MideaRange &reported, MideaRange &r) {
    r = MideaRange{fmaxf(reported.min, TARGET_FLOOR), reported.max};
    return r.min <= r.max && r.max <= TARGET_CEILING;
  }
  static bool inRange(float t, const MideaRange &r) { return t >= r.min && t <= r.max; }
  // Give up the set command under way: its queued frames leave the queue and a set frame on the wire is not resent, so
  // nothing of it goes to a unit that stopped answering. Queued notifies and queries stay.
  void abandonSet() {
    size_t kept = 0;
    for (size_t i = 0; i < qLen_; i++) {
      if (queue_[i].type != MIDEA_T_CONTROL) queue_[kept++] = queue_[i];
    }
    qLen_ = kept;
    if (waiting_ && req_.type == MIDEA_T_CONTROL) waiting_ = false;
    sendControl_ = false;
  }
  // A command can be taken: the unit is answering and has reported its status on this link.
  bool ready(String &err) const {
    if (linkUp() && fresh_) return true;
    err = F("no status from the unit");
    return false;
  }

  // What the unit is set to, or is about to be: the set command on the wire, else the last status.
  Setting expected() const { return sendControl_ ? sent_ : Setting{currentMode(), st_.preset}; }

  // The queued mode and preset put on top of from. Switching on brings back the preset the unit had when it went off
  // (AirConditioner.cpp:53-54), another mode change drops a preset the new mode does not have (:55-56), and a preset
  // asked for is taken only if the mode has it (:58-61).
  // Departure from the source: it restores the remembered preset without checking the new mode (:53-54). Here that
  // preset is dropped too if the mode does not have it, so that switching on never sends a pair that the source's own
  // preset rules (:22-39) refuse, such as eco with heat.
  Setting planned(Setting from) const {
    Setting next = from;
    if (pending_.mode != -1 && rawMode(pending_.mode) != from.mode) {
      next.mode = rawMode(pending_.mode);
      if (from.mode == MM_OFF) next.preset = lastPreset_;
      if (!presetAllowed(next.mode, next.preset)) next.preset = MP_NONE;
    }
    if (pending_.preset != -1 && presetAllowed(next.mode, pending_.preset)) next.preset = pending_.preset;
    return next;
  }

  // One byte into the receiver; true when rx_ holds a valid frame. A frame starts with AA, its length byte is above
  // 10 and it is length + 1 bytes long (src/Appliance/ApplianceBase.cpp:30-48).
  bool receive(uint8_t b) {
    if (rxLen_ == 0 && b != MIDEA_START) {
      junk_++;
      return false;
    }
    rx_[rxLen_++] = b;
    if (rxLen_ <= MIDEA_OFS_LENGTH) return false;
    size_t total = static_cast<size_t>(rx_[MIDEA_OFS_LENGTH]) + 1;  // at most MIDEA_FRAME_MAX
    if (total > MIDEA_OFS_DATA + 1) {
      if (rxLen_ < total) return false;
      if (mideaFrameValid(rx_, rxLen_)) return true;
    }
    junk_ += rxLen_;
    rxLen_ = 0;
    return false;
  }

  // A valid frame (src/Appliance/ApplianceBase.cpp:69-73, 93-117).
  void handle(uint32_t now) {
    if (isEcho()) return;
    rxFrames_++;
    if (rx_[MIDEA_OFS_APPTYPE] == MIDEA_APP_AC) acFrames_++;
    heard_ = true;
    lastFrameMs_ = now;
    proto_ = rx_[MIDEA_OFS_PROTOCOL];
    uint8_t type = rx_[MIDEA_OFS_TYPE];
    // The answer to the request on the wire: same frame type and status data (ApplianceBase.cpp:22-28, 94-107,
    // AirConditioner.cpp:201-203). The capability request is answered by B5 data instead (:153-155); a status that
    // arrives while it is open is handled below like any other.
    if (waiting_ && req_.capabilities) {
      if (type == req_.type && takeCapabilities(now)) return;
    } else if (waiting_ && type == req_.type && takeStatus(now)) {
      if (req_.endsControl) sendControl_ = false;  // onSuccess of a set (AirConditioner.cpp:110-113)
      waiting_ = false;
      return;
    }
    if (type == MIDEA_T_NETWORK_NOTIFY) return;  // ApplianceBase.cpp:108-110
    if (type == MIDEA_T_QUERY_NETWORK) {
      // ApplianceBase.cpp:112-115, 190-192: answered at once with the network frame, type 0x63.
      if (listenOnly_ || !acUartCanSend()) return;
      Request r;
      buildNetwork(r, MIDEA_T_QUERY_NETWORK);
      uint8_t f[MIDEA_FRAME_MAX];
      size_t n = mideaBuildFrame(f, r.type, proto_, r.data, r.n);
      send(f, n, now);
      return;
    }
    // A reply nobody here waits for: a late answer after a resend, or the answer to another master while listening.
    // Its status is taken as well (the source drops it: ApplianceBase.cpp:116 with no m_onRequest). So are the records
    // of a capability reply: after a resend the late first reply can end the request before the follow-up's reply.
    if ((type == MIDEA_T_QUERY || type == MIDEA_T_CONTROL) && !takeStatus(now) && type == MIDEA_T_QUERY) {
      bool more = false;
      mideaParseCapabilities(rx_, rxLen_, caps_, more);
    }
  }

  // Decode a status reply in rx_; false if rx_ holds other data (AirConditioner.cpp:201-224).
  bool takeStatus(uint32_t now) {
    MideaStatus s;
    if (!mideaParseStatus(rx_, rxLen_, s)) return false;
    uint8_t before = statusKnown_ ? currentMode() : static_cast<uint8_t>(MM_OFF);  // AirConditioner.h:55
    uint8_t after = s.power ? s.mode : static_cast<uint8_t>(MM_OFF);
    if (before != after && after == MM_OFF) lastPreset_ = st_.preset;  // AirConditioner.cpp:208-213
    st_ = s;
    statusKnown_ = true;
    fresh_ = true;
    uint8_t unknown = 0;
    if (!mideaDecodeStatus(rx_, rxLen_, neutral_, &unknown)) neutral_.valid = false;
    unknownFields += unknown;
    neutral_.ms = now;
    askCapabilities();
    return true;
  }

  // Network frame data with the WiFi state of now (src/Appliance/ApplianceBase.cpp:122-139, 181-186).
  void buildNetwork(Request &r, uint8_t type) {
    IPAddress a = WiFi.localIP();
    uint8_t ip[4] = {a[0], a[1], a[2], a[3]};
    uint8_t f[MIDEA_FRAME_MAX];
    size_t n = mideaBuildNetwork(f, type, 0, WiFi.isConnected(), mideaSignalLevel(WiFi.RSSI()), ip);
    fromFrame(r, f, n, false, false);
  }

  // Keep the data part of a built frame (between the header and CS).
  static void fromFrame(Request &r, const uint8_t *f, size_t n, bool reply, bool endsControl) {
    r.type = f[MIDEA_OFS_TYPE];
    r.n = static_cast<uint8_t>(n - MIDEA_OFS_DATA - 1);
    memcpy(r.data, f + MIDEA_OFS_DATA, r.n);
    r.reply = reply;
    r.endsControl = endsControl;
    r.capabilities = false;
  }

  // Turn the queued fields into set frames: work out the settings the unit should have, compare them with its status
  // and send what differs (rules: src/Appliance/AirConditioner/AirConditioner.cpp:41-102).
  void buildControl() {
    if (!hasPending() || !fresh_ || sendControl_ || qLen_ > QUEUE_MAX - 2) return;
    Setting now = expected();
    Setting want = planned(now);
    uint8_t fan = st_.fan, swing = st_.swing;
    if (want.mode != MM_OFF) {
      // Auto mode and presets run with fan auto (AirConditioner.cpp:63-67); fan and swing of an off unit stay.
      if (want.mode == MM_AUTO || want.preset != MP_NONE) fan = MIDEA_FAN_AUTO;
      else if (pending_.fan != -1) fan = rawFan(pending_.fan);
      if (pending_.swing != -1) swing = rawSwing(pending_.swing);
    }
    // A queued set point that no longer fits (the limits or the unit's mode changed after it was taken) is not sent;
    // apply() has accepted it by then, so the reason is kept for extrasJson().
    MideaRange range = rangeFor(want.mode);
    bool newTarget = !std::isnan(pending_.target) && inRange(pending_.target, range);
    // A preset queued before a mode that does not have it is left out by planned().
    const char *preset = pending_.preset > MP_NONE && want.preset != pending_.preset ? presetNotSent(pending_.preset)
                                                                                     : pending_.dropped;
    if (!std::isnan(pending_.target) && !newTarget) {
      snprintf_P(lastError_, sizeof(lastError_), PSTR("set point %.1f not sent (%.1f..%.1f)"), pending_.target,
                 range.min, range.max);
    } else if (preset) {
      strncpy_P(lastError_, preset, sizeof(lastError_) - 1);
      lastError_[sizeof(lastError_) - 1] = '\0';
    } else if (pending_.fan != -1 && fan != rawFan(pending_.fan)) {
      // Accepted before the mode, preset or power state changed under it: reported like a dropped set point.
      snprintf_P(lastError_, sizeof(lastError_), PSTR("fan speed not sent"));
    } else if (pending_.swing != -1 && swing != rawSwing(pending_.swing)) {
      snprintf_P(lastError_, sizeof(lastError_), PSTR("swing not sent"));
    }
    float target = newTarget ? pending_.target : st_.target;
    const bool wantFahrenheit = pending_.fahrenheit != -1 ? pending_.fahrenheit == 1 : fahrenheit();
    clearPending();
    bool modeChanged = want.mode != now.mode;
    // This module's rule, not the source's: a mode change without a new set point moves the copied one into the limits
    // of the new mode, so that no set frame carries a mode together with a set point outside its limits.
    if (modeChanged && !newTarget) target = fminf(fmaxf(target, range.min), range.max);
    if (!modeChanged && want.preset == now.preset && fan == st_.fan && swing == st_.swing && target == st_.target &&
        wantFahrenheit == fahrenheit())
      return;

    MideaSet s;
    memcpy(s.status, st_.raw, sizeof(s.status));
    // A set frame starts from these status bytes; the Fahrenheit bit is changed in the copy (StatusData.h:116).
    if (wantFahrenheit) s.status[MIDEA_RAW_FAHRENHEIT_AT] |= MIDEA_RAW_FAHRENHEIT_BIT;
    else s.status[MIDEA_RAW_FAHRENHEIT_AT] &= static_cast<uint8_t>(~MIDEA_RAW_FAHRENHEIT_BIT);
    s.mode = want.mode;
    s.preset = want.preset;
    s.fan = fan != st_.fan ? fan : -1;
    s.swing = swing != st_.swing ? swing : -1;
    s.target = target != st_.target ? target : NAN;
    s.beeper = beeper_;  // off unless the beeper setting is on (ApplianceBase.h:88)
    s.proto = 0;       // the frame is rebuilt with the current protocol byte when sent
    uint8_t f[MIDEA_FRAME_MAX];
    Request last;
    fromFrame(last, f, mideaBuildSet(s, f), true, true);
    pushFront(last);
    // AirConditioner.cpp:87-97: after a mode change the unit first gets the frame without the preset, then the one
    // with it; both go ahead of queued requests.
    if (modeChanged && want.preset != MP_NONE && want.preset != MP_SLEEP) {
      s.preset = MP_NONE;
      s.beeper = false;  // AirConditioner.cpp:91: the first of the two frames asks for no beep
      Request first;
      fromFrame(first, f, mideaBuildSet(s, f), true, false);
      pushFront(first);
    }
    sent_ = want;
    sendControl_ = true;
  }

  // Send req_ framed with the current protocol byte.
  void sendRequest(uint32_t now) {
    uint8_t f[MIDEA_FRAME_MAX];
    size_t n = mideaBuildFrame(f, req_.type, proto_, req_.data, req_.n);
    send(f, n, now);
  }

  // Every frame starts the 1000 ms period (ApplianceBase.cpp:219-229).
  void send(const uint8_t *f, size_t n, uint32_t now) {
    acUartWrite(f, n);
    noteSent(f, n);
    txFrames_++;
    busy_ = true;
    sentMs_ = now;
  }

  bool pushBack(const Request &r) {
    if (qLen_ >= QUEUE_MAX) return false;
    queue_[qLen_++] = r;
    return true;
  }
  void pushFront(const Request &r) {
    for (size_t i = qLen_; i > 0; i--) queue_[i] = queue_[i - 1];
    queue_[0] = r;
    qLen_++;
  }
  void popFront() {
    for (size_t i = 1; i < qLen_; i++) queue_[i - 1] = queue_[i];
    qLen_--;
  }

  // Notify, status query, capability request and the two frames of one set command fit at once.
  static const size_t QUEUE_MAX = 5;

  bool running_ = false;
  bool listenOnly_ = false;  // nothing is transmitted: detecting_ or paused_
  bool detecting_ = false;   // set by setListenOnly()
  bool paused_ = false;      // set by setPaused()
  uint32_t acFrames_ = 0;    // frames of appliance type 0xAC since begin()
  uint8_t rx_[MIDEA_FRAME_MAX];
  size_t rxLen_ = 0;
  uint32_t rxMs_ = 0;  // millis() of the last byte received
  uint8_t echo_[MIDEA_FRAME_MAX];  // the frame written to the line last
  size_t echoLen_ = 0;
  uint32_t echoMs_ = 0;            // when it was written
  uint8_t proto_ = 0;
  Request queue_[QUEUE_MAX];
  size_t qLen_ = 0;
  Request req_ = {};
  bool waiting_ = false;
  uint8_t remain_ = 0;
  uint32_t reqMs_ = 0;
  bool busy_ = false;
  uint32_t sentMs_ = 0;
  bool notifyDue_ = false;
  uint32_t notifyMs_ = 0;
  bool sendControl_ = false;
  Setting sent_ = {};             // what the set command on the wire asks for, while sendControl_
  bool heard_ = false;            // a valid frame since the link was last dropped
  uint32_t lastFrameMs_ = 0;
  bool fresh_ = false;            // a status since the link was last dropped
  bool statusKnown_ = false;      // a status since begin()
  MideaStatus st_ = {};
  uint8_t lastPreset_ = MP_NONE;
  bool capsAsked_ = false;       // the capability request is queued, on the wire or done
  bool capsAnswered_ = false;    // its answer is complete
  bool capsSecondSent_ = false;  // the follow-up to the last send of the first request has gone out
  bool capsFollowed_ = false;    // the request under way has had its sends given back for a follow-up
  MideaCaps caps_ = {};          // what the unit has reported since begin()
  uint8_t capsMore_[MIDEA_FRAME_MAX] = {0};  // the "more" reply the last follow-up answered
  size_t capsMoreLen_ = 0;
  char lastError_[48] = "";      // why an accepted set point was not sent; "" if there is nothing to report
  uint8_t msgId_ = 0;  // FrameData.cpp:15: starts at 0
  Pending pending_ = {-1, NAN, -1, -1, -1, -1, nullptr};
  bool beeper_ = false;          // the beeper setting; kept across begin()
  ClimateState neutral_ = {};
  uint32_t rxFrames_ = 0, txFrames_ = 0, junk_ = 0;
  uint32_t framesAtBegin_ = 0;
};

MideaProtocol instance;

}  // namespace

AcProtocol &mideaProtocol() { return instance; }
uint32_t mideaUnknownFields() { return unknownFields; }
