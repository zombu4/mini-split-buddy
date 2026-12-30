// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// proto_midea.cpp - link driver of the Midea UART protocol. The dongle speaks first: it polls the status, asks once
// for the capabilities, sends set frames, answers the unit's network query and sends a network notify every 2 minutes.
// The behaviour follows the appliance code of dudanov/MideaUART (MIT license), cited as file:line of that repository:
//   src/Appliance/ApplianceBase.cpp, include/Appliance/ApplianceBase.h        request queue, timing, network frames
//   src/Appliance/AirConditioner/AirConditioner.cpp                           status poll, set logic, presets
//   include/Helpers/Helpers.h:25                                              Optional::hasUpdate: "field changed"
// The property frames (B0 / B1: self clean, breeze away, swing angles, and with MSB_TELEMETRY fresh air, jet cool,
// quiet outdoor unit, iECO and gear) are not in that library; midea_frame.h cites msmart-ng and midea-local for them.
// The last five come from the published sources only: none has been tried on a unit.
#include "proto_midea.h"
#include "midea_frame.h"
#include "../acuart.h"
#include "../bridge.h"
#include "../hal/station.h"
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

// An unanswered read of 0x0039 keeps the last value this often; then whether a clean runs is not known any more, so
// that a unit that stops answering the property cannot keep every command refused.
const uint8_t CLEAN_READ_MISSES = 3;
// The swing angles that can be written. The sources also name 0 (msmart-ng device.py:55-63, midea-local
// devices/ac/__init__.py:222-237), but the owner's MRCOOL refuses it (result 0x11, on hardware 2026-12-28): 0 is what
// that unit reports while it holds no fixed angle, so it is read and shown, never written or restored.
bool anglePosition(long n) { return n == 1 || n == 25 || n == 50 || n == 75 || n == 100; }
// RestoreSnap::data of this module: mode (MideaMode), set point in half degrees, raw fan byte, raw swing nibble,
// preset, flags, vertical and horizontal swing angle (SNAP_NO_ANGLE: not known). With MSB_TELEMETRY then the fresh-air
// speed (0 = off), the gear level (0 = not known; no level is 0) and SNAP_* bits of the further controls; all three
// are 0 in a snapshot taken without them, which restores none.
enum SnapAt : uint8_t {
  SN_MODE, SN_TARGET, SN_FAN, SN_SWING, SN_PRESET, SN_FLAGS, SN_ANGLE_V, SN_ANGLE_H,
#ifdef MSB_TELEMETRY
  SN_FRESH, SN_GEAR, SN_MORE,
#endif
};
#ifdef MSB_TELEMETRY
const uint8_t SNAP_FRESH_KNOWN = 0x01, SNAP_JET_KNOWN = 0x02, SNAP_JET_ON = 0x04, SNAP_SILENT_KNOWN = 0x08,
              SNAP_SILENT_ON = 0x10, SNAP_IECO_KNOWN = 0x20, SNAP_IECO_ON = 0x40;
#endif
const uint8_t SNAP_IONIZER = 0x01, SNAP_FAHRENHEIT = 0x02, SNAP_BREEZE_KNOWN = 0x04, SNAP_BREEZE_ON = 0x08;
const uint8_t SNAP_NO_ANGLE = 0xFF;

// The properties read and written with B1 / B0 frames, in the order they are first read: self clean goes first.
enum PropIx : uint8_t {
  PI_CLEAN, PI_BREEZE, PI_ANGLE_V, PI_ANGLE_H,
#ifdef MSB_TELEMETRY
  PI_FRESH, PI_JET, PI_SILENT, PI_IECO, PI_GEAR,
#endif
  PI_COUNT
};
const uint16_t PROP_IDS[PI_COUNT] = {MIDEA_PROP_SELF_CLEAN, MIDEA_PROP_BREEZE_AWAY, MIDEA_PROP_SWING_ANGLE_V,
                                     MIDEA_PROP_SWING_ANGLE_H,
#ifdef MSB_TELEMETRY
                                     MIDEA_PROP_FRESH_AIR, MIDEA_PROP_JET_COOL, MIDEA_PROP_OUTDOOR_SILENT,
                                     MIDEA_PROP_IECO, MIDEA_PROP_GEAR,
#endif
};
// A set of properties, one bit per PropIx.
#ifdef MSB_TELEMETRY
using PropMask = uint16_t;
#else
using PropMask = uint8_t;
#endif
constexpr PropMask propBit(uint8_t i) { return static_cast<PropMask>(1u << i); }
const PropMask PROP_ALL = (1u << PI_COUNT) - 1;
// A routine property read takes the place of one request after this many status polls.
const uint8_t PROP_EVERY = 5;
#ifdef MSB_TELEMETRY
// The group queries (midea_frame.h) take routine read slots in turn with the properties (midea-props-design.md,
// Addendum 22 critique B5). A group that misses this many answers in a row is not asked again before the link is lost
// or the module starts again.
const uint8_t GROUP_MISSES = 3;
#endif
// Breeze away on the wire: 02 on, 01 off (msmart-ng command.py:143-144, 166-167; midea-local message.py:1159-1165).
// On and off were accepted and read back by the owner's MRCOOL (2026-12-28).
const uint8_t BREEZE_RAW_ON = 2;
const uint8_t BREEZE_RAW_OFF = 1;

// The extras key of a property, in flash.
const char *propKey(uint8_t i) {
  switch (i) {
    case PI_CLEAN: return PSTR("self_clean");
    case PI_BREEZE: return PSTR("breeze_away");
    case PI_ANGLE_V: return PSTR("swing_angle_v");
#ifdef MSB_TELEMETRY
    case PI_FRESH: return PSTR("fresh_air");
    case PI_JET: return PSTR("jet_cool");
    case PI_SILENT: return PSTR("outdoor_silent");
    case PI_IECO: return PSTR("ieco");
    case PI_GEAR: return PSTR("gear");
#endif
    default: return PSTR("swing_angle_h");
  }
}

// What a request is, and with it which reply ends it.
enum ReqKind : uint8_t {
  RQ_PLAIN,  // status query, set frame, network notify: a status (C0) reply
  RQ_CAPS,   // the capability request: a B5 reply (AirConditioner.cpp:153-155)
  RQ_PROP,   // a property frame: a B1 / B0 reply. Queued empty and filled when it is sent.
#ifdef MSB_TELEMETRY
  RQ_GROUP,  // a group query: its C1 reply. Sent once; made from a queued RQ_PROP whose turn goes to a group.
#endif
};

// One queued request: frame type and data (with its CRC-8). The frame around it is built when it is sent, with the
// protocol byte of the last frame received (src/Appliance/ApplianceBase.cpp:70, 219-222).
struct Request {
  uint8_t type;
  uint8_t n;
  uint8_t data[25];   // the longest data is the set data, 24 bytes + CRC-8
  bool reply;         // wait for an answer (requests with onData in the source, ApplianceBase.cpp:85-90)
  bool endsControl;   // its end, answered or not, finishes a set command (AirConditioner.cpp:110-117)
  uint8_t kind;       // ReqKind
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
    capsGivenUp_ = false;
    caps_ = MideaCaps{};
    lastError_[0] = '\0';
    clearPending();
    failed_ = replaced_ = 0;
    sentKeys_ = 0;
    cleanSend_ = CSEND_NONE;
    wireMask_ = 0;
    clearWrites();
    forgetProperties();
#ifdef MSB_TELEMETRY
    forgetGroups();
#endif
    statusOwed_ = false;
    polls_ = 0;
    nextRead_ = 0;
    neutral_ = ClimateState{};
    neutral_.target = NAN;
    neutral_.room = NAN;
    neutral_.outdoor = NAN;
  }

  void end() override {
    running_ = false;
    dropLink();  // first: it looks at what is on the wire
    qLen_ = 0;
    waiting_ = false;
    sendControl_ = false;
  }

  // One pass in the order of ApplianceBase::loop (src/Appliance/ApplianceBase.cpp:63-91): timers, receive, send.
  void loop() override {
    if (!running_) return;
    uint32_t now = millis();
#ifdef MSB_TELEMETRY
    expireGroups(now);
#endif
    if (!acUartActive()) return;

    if (heard_ && !linkUp()) dropLink();  // silent for LINK_WINDOW_MS

    // Period timer (ApplianceBase.cpp:223-228): sending is allowed again 1000 ms after the last frame.
    if (busy_ && now - sentMs_ >= PERIOD_MS) busy_ = false;
    // Response timer (ApplianceBase.cpp:196-210): resend after 2000 ms, give up after the third send.
    if (waiting_ && now - reqMs_ >= TIMEOUT_MS) {
      if (--remain_ == 0) {
        // A unit that does not answer the capability request keeps the default range and stays linked
        // (AirConditioner.cpp:167-171). Any other request without an answer means the link is gone; that also ends a
        // set command, as its onError does (:114-117). A property request is this module's own addition: it is given up
        // alone and the link stays.
        if (req_.kind == RQ_CAPS) capsGivenUp_ = true;
        else if (req_.kind == RQ_PROP) propertyUnanswered();
#ifdef MSB_TELEMETRY
        else if (req_.kind == RQ_GROUP) groupUnanswered();  // counted for that group only; the link stays
#endif
        else dropLink();
        waiting_ = false;
      } else {
        // A resend repeats the first request, so its "more" reply gets the follow-up again (AirConditioner.cpp:156-159).
        if (req_.kind == RQ_CAPS) capsSecondSent_ = false;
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
      // m_onIdle -> m_getStatus (AirConditioner.h:25, AirConditioner.cpp:175-182); sent on the next pass. Now and then a
      // property frame takes the turn (propertyTurn()).
      Request r = {};
      if (propertyTurn()) {
        r.type = MIDEA_T_QUERY;
        r.reply = true;
        r.kind = RQ_PROP;
      } else {
        uint8_t f[MIDEA_FRAME_MAX];
        size_t n = mideaBuildQuery(f, msgId_++, 0);  // FrameData.h:32: the id grows by one per query
        fromFrame(r, f, n, true, false);
        statusOwed_ = false;
        if (polls_ < PROP_EVERY) polls_++;
      }
      pushBack(r);
      return;
    }
    // ApplianceBase.cpp:81-90: send the next request; wait for its answer if it has one.
    req_ = queue_[0];
    popFront();
    // What a property frame carries is decided now, on the state of now: a set frame may have gone out since its turn
    // was given.
    uint8_t sends = ATTEMPTS;
    if (req_.kind == RQ_PROP && !buildProperty(sends)) return;
    sendRequest(now);
    if (req_.reply) {
      waiting_ = true;
      remain_ = sends;
      reqMs_ = now;
    }
  }

  // The unit is answering: a valid frame arrived within LINK_WINDOW_MS and no request has been given up since.
  bool linkUp() const override { return heard_ && millis() - lastFrameMs_ < LINK_WINDOW_MS; }
  const ClimateState &state() const override { return neutral_; }
#ifdef MSB_TELEMETRY
  void readings(UnitReadings &out) const override {
    if (groupValid_[0]) {  // group 1
      out.coilIndoor = group_.coilIndoor;
      out.coilOutdoor = group_.coilOutdoor;
      out.discharge = group_.discharge;
      out.compressorHz = group_.compressorHz;
      out.compressorTargetHz = group_.compressorTargetHz;
      out.compressorAmps = group_.compressorAmps;
      if (group_.supplyVolts) out.supplyVolts = group_.supplyVolts;  // 0 = no reading
    }
    if (groupValid_[1]) {  // group 2
      out.indoorFanTargetRpm = group_.indoorFanTargetRpm;
      out.indoorFanRpm = group_.indoorFanRpm;
    }
    if (groupValid_[2]) {  // group 5
      out.outdoorFanRpm = group_.outdoorFanRpm;
      out.defrost = group_.defrost;
      if (group_.humidity >= 1 && group_.humidity <= 100) out.humidity = group_.humidity;  // 0 = no sensor
    }
    if (groupValid_[3]) out.outdoorPowerW = group_.outdoorPowerW;  // group 7
    // What the status carries, while the last one is as young as a group's values have to be. The filter alert and the
    // target humidity only of a unit whose capability reply offers them.
    if (fresh_ && millis() - neutral_.ms <= groupStaleMs()) {
      out.display = st_.display;
      out.followMe = st_.followMe;
      if (caps_.filterReminder) out.filterAlert = st_.filterAlert;
      if (caps_.targetHumidity && st_.targetHumidity > 0) out.targetHumidity = st_.targetHumidity;
    }
  }
#endif
  // A set command queued or on the wire, a property waiting to be written, or a write on the wire (Addendum 17
  // critique B1).
  bool busy() const override {
    return hasPending() || sendControl_ || writeWaiting() ||
           (waiting_ && req_.kind == RQ_PROP && req_.type == MIDEA_T_CONTROL);
  }
  KeyMask failedKeys() const override { return failed_; }
  KeyMask replacedKeys() const override { return replaced_ & failed_; }
  // Set frames and property writes are numbered apart: a held write keeps its number while set frames complete.
  void numbered(uint16_t seq) override {
    if (!seq) propAsked_ = false;
    if (hasPending() && !setQueued_) setQueued_ = seq;
    // Only a command that asked for a property write waits for the writes that are waiting.
    if (propAsked_ && writeWaiting() && !propQueued_) propQueued_ = seq;
  }
  uint16_t unfinished() const override {
    const bool wire = waiting_ && req_.kind == RQ_PROP && req_.type == MIDEA_T_CONTROL;
    return olderSeq(olderSeq(hasPending() ? setQueued_ : 0, sendControl_ ? setWire_ : 0),
                    olderSeq(writeWaiting() ? propQueued_ : 0, wire ? propWire_ : 0));
  }

  // Modes (StatusData.h:10-23), 0.5 degree set points (StatusData.cpp:13-14, 18-26), vertical and horizontal swing
  // (StatusData.h:42-51), outdoor temperature (StatusData.cpp:37), turbo and silent fan (StatusData.h:28-38). These are
  // what the protocol carries; a given unit may lack some of them. CAP_SELF_CLEAN only once the unit's capability
  // reply has reported active clean (Capabilities.cpp:17, 96-97): the start is the property 0x0039 (MRCOOL capture
  // 2026-12-27).
  uint32_t caps() const override {
    const uint32_t c = CAP_HEAT | CAP_DRY | CAP_FAN_ONLY | CAP_SWING_V | CAP_SWING_H | CAP_HALF_DEG | CAP_OUTDOOR |
                       CAP_TURBO | CAP_QUIET;
    return caps_.activeClean ? c | CAP_SELF_CLEAN : c;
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
  bool apply(const ClimateCommand &in, String &err) override {
    ClimateCommand c = in;
    c.target = setPointStep(c.target, true);
    if (silenced(err)) return false;
    if (c.mode < -1 || c.mode > CL_FAN) { err = F("bad mode"); return false; }
    if (c.fan < -1 || c.fan > CF_QUIET) { err = F("bad fan"); return false; }
    if (c.swing < -1 || c.swing > CS_BOTH) { err = F("bad swing"); return false; }
    if (!ready(err)) return false;
    // While a self clean runs, only a command that switches the unit on is taken.
    if (busyCleaning() && c.mode <= CL_OFF) { err = F("cleaning: only power on is accepted"); return false; }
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
    accept(commandKeys(c) & ~keyBit(AK_POWER));
    if (c.mode != -1) supersede();
    lastError_[0] = '\0';
    // A power or mode command takes the place of a self clean that has not gone out, so that no start follows an off.
    // Anything else goes first and the start after it.
    if (c.mode != -1) cancelClean(CSEND_REPLACED);
    if (next.mode != MM_OFF) {
      // Switching on ends a self clean that runs: read it again.
      if (cleaning()) {
        due_ |= propBit(PI_CLEAN);
        lag_ &= static_cast<PropMask>(~propBit(PI_CLEAN));
      }
    }
    return true;
  }

  // The start is the B0 property 0x0039 = 01 (MRCOOL capture 2026-12-27: accepted by a running unit, which switched off
  // and showed "CL"). Taken from a unit that is on or off; a start from off is untried on hardware until the hardware
  // test. A stop (00) is in the sources only and is not offered.
  bool startSelfClean(String &err) override {
    if (silenced(err)) return false;
    if (!caps_.activeClean) { err = F("not supported"); return false; }
    if (!ready(err)) return false;
    if (cleaning()) { err = F("already cleaning"); return false; }
    if (want_[PI_CLEAN] >= 0 || cleanOnWire()) { err = F("self clean already queued"); return false; }
    want_[PI_CLEAN] = 1;
    cleanSend_ = CSEND_PENDING;
    lastError_[0] = '\0';
    return true;
  }
  CleanSend selfCleanOutcome() const override { return cleanSend_; }
  int8_t selfCleanRunning() const override {
    if (!caps_.activeClean || !linkUp() || !fresh_ || val_[PI_CLEAN] < 0) return -1;
    return static_cast<int8_t>(val_[PI_CLEAN]);
  }

  bool restoreSupported() const override { return true; }
  // The MRCOOL's clean took 31 to 33 minutes, polled every 2 minutes (measured on an MRCOOL unit, 2026-12-27): an end
  // before 29 minutes means it was stopped, and none by 50 minutes is given up.
  void cleanDuration(uint32_t &minS, uint32_t &maxS) const override {
    minS = 29 * 60;
    maxS = 50 * 60;
  }

  bool restoreSnapshot(RestoreSnap &out) const override {
    if (!linkUp() || !fresh_ || !st_.power || cleaning() || std::isnan(st_.target)) return false;
    const int8_t mode = storedMode();
    if (mode < 0) return false;
    out = RestoreSnap{};
    out.proto = PROTO_MIDEA;
    out.mode = mode;
    out.data[SN_MODE] = st_.mode;
    out.data[SN_TARGET] = static_cast<uint8_t>(lroundf(st_.target * 2.0f));
    out.data[SN_FAN] = st_.fan;
    out.data[SN_SWING] = st_.swing;
    out.data[SN_PRESET] = st_.preset;
    uint8_t flags = 0;
    if (ionizer()) flags |= SNAP_IONIZER;
    if (fahrenheit()) flags |= SNAP_FAHRENHEIT;
    if (caps_.breezeAway && val_[PI_BREEZE] >= 0)
      flags |= val_[PI_BREEZE] == 1 ? SNAP_BREEZE_KNOWN | SNAP_BREEZE_ON : SNAP_BREEZE_KNOWN;
    out.data[SN_FLAGS] = flags;
    out.data[SN_ANGLE_V] = caps_.swingAngleV && val_[PI_ANGLE_V] >= 0 ? static_cast<uint8_t>(val_[PI_ANGLE_V])
                                                                      : SNAP_NO_ANGLE;
    out.data[SN_ANGLE_H] = caps_.swingAngleH && val_[PI_ANGLE_H] >= 0 ? static_cast<uint8_t>(val_[PI_ANGLE_H])
                                                                      : SNAP_NO_ANGLE;
#ifdef MSB_TELEMETRY
    uint8_t more = 0;
    if (caps_.freshAir && val_[PI_FRESH] >= 0) {
      more |= SNAP_FRESH_KNOWN;
      out.data[SN_FRESH] = static_cast<uint8_t>(val_[PI_FRESH]);
    }
    if (caps_.jetCool && val_[PI_JET] >= 0) more |= val_[PI_JET] ? SNAP_JET_KNOWN | SNAP_JET_ON : SNAP_JET_KNOWN;
    if (caps_.outdoorSilent && val_[PI_SILENT] >= 0)
      more |= val_[PI_SILENT] ? SNAP_SILENT_KNOWN | SNAP_SILENT_ON : SNAP_SILENT_KNOWN;
    if (caps_.ieco && val_[PI_IECO] >= 0) more |= val_[PI_IECO] ? SNAP_IECO_KNOWN | SNAP_IECO_ON : SNAP_IECO_KNOWN;
    if (caps_.gear && val_[PI_GEAR] >= 0) out.data[SN_GEAR] = static_cast<uint8_t>(val_[PI_GEAR]);
    out.data[SN_MORE] = more;
#endif
    return true;
  }

  // The settings go out through the module's own set path, so its mode rules apply (fan auto in auto mode and with a
  // preset); the property frames follow the set frame.
  bool restoreApply(const RestoreSnap &s, String &err) override {
    if (silenced(err) || !ready(err)) return false;
    if (s.proto != PROTO_MIDEA || s.mode <= CL_OFF || s.mode > CL_FAN) { err = F("bad snapshot"); return false; }
    if (cleaning()) { err = F("cleaning: only power on is accepted"); return false; }
    const uint8_t flags = s.data[SN_FLAGS];
    // The snapshot takes the place of what a user still has queued: that has failed (Addendum 17 critique S6). A
    // property that the snapshot writes with another value counts as well.
    const KeyMask user = queuedKeys_;
    int16_t before[PI_COUNT];
    memcpy(before, want_, sizeof(before));
    clearPending();
    const KeyMask own = keyBit(AK_MODE) | keyBit(AK_TARGET) | keyBit(AK_FAN) | keyBit(AK_SWING);
    took(own);
    replace(user);
    queuedKeys_ = own;
    pending_.mode = s.mode;
    pending_.target = s.data[SN_TARGET] / 2.0f;
    pending_.rawFan = s.data[SN_FAN];
    pending_.rawSwing = s.data[SN_SWING];
    pending_.preset = static_cast<int8_t>(s.data[SN_PRESET]);
    pending_.fahrenheit = (flags & SNAP_FAHRENHEIT) ? 1 : 0;
    if (caps_.anion) pending_.ionizer = (flags & SNAP_IONIZER) ? 1 : 0;
    if (caps_.breezeAway && (flags & SNAP_BREEZE_KNOWN) && breezeMode(s.data[SN_MODE]))
      want_[PI_BREEZE] = (flags & SNAP_BREEZE_ON) ? 1 : 0;
    if (caps_.swingAngleV && anglePosition(s.data[SN_ANGLE_V])) want_[PI_ANGLE_V] = s.data[SN_ANGLE_V];
    if (caps_.swingAngleH && anglePosition(s.data[SN_ANGLE_H])) want_[PI_ANGLE_H] = s.data[SN_ANGLE_H];
#ifdef MSB_TELEMETRY
    // A speed or level that is outside the lists is not written back.
    const uint8_t more = s.data[SN_MORE];
    if (caps_.freshAir && (more & SNAP_FRESH_KNOWN) && freshListed(s.data[SN_FRESH])) want_[PI_FRESH] = s.data[SN_FRESH];
    if (caps_.jetCool && (more & SNAP_JET_KNOWN)) want_[PI_JET] = (more & SNAP_JET_ON) ? 1 : 0;
    if (caps_.outdoorSilent && (more & SNAP_SILENT_KNOWN)) want_[PI_SILENT] = (more & SNAP_SILENT_ON) ? 1 : 0;
    if (caps_.ieco && (more & SNAP_IECO_KNOWN) && (!(more & SNAP_IECO_ON) || iecoMode(s.data[SN_MODE])))
      want_[PI_IECO] = (more & SNAP_IECO_ON) ? 1 : 0;
    if (gearListed(s.data[SN_GEAR])) want_[PI_GEAR] = s.data[SN_GEAR];
#endif
    for (uint8_t i = PI_BREEZE; i < PI_COUNT; i++) {
      if (want_[i] >= 0) took(propKeys(propBit(i)));
      if (before[i] >= 0 && want_[i] != before[i]) replace(propKeys(propBit(i)));
    }
    lastError_[0] = '\0';
    return true;
  }

  // Discovery waits for the capability answer (or for the request to be given up) and then for one read of every
  // property the unit has. A module that cannot send never gets either and does not hold discovery back.
  bool discoveryReady() const override {
    if (listenOnly_ || !acUartCanSend()) return true;
    return (capsAnswered_ || capsGivenUp_) && !(unread_ & supported());
  }

  // Presets of the source shown as switches (StatusData.cpp:62-72), the unit's Fahrenheit display (StatusData.h:115)
  // and the beeper choice of this module; "{}" until the unit has reported its status. The unit reports no beeper
  // state (StatusData.h:110-113 only sets it): "beeper" is what the next set frames will carry.
  // Then what the unit's capability reply offers: "self_clean" (running, a reading), "breeze_away", "ionizer" (status
  // byte, see MIDEA_RAW_ANION_AT) and the swing angles as numbers. A property is left out until a reply has named its
  // value. "last_error" is there while an accepted change has been left out of a frame or refused and no command has been accepted
  // since.
  void extrasJson(String &out) const override {
    if (!statusKnown_) { out = "{}"; return; }
    char buf[MIDEA_EXTRAS_MAX];
    size_t n = 0;
    append(buf, n, PSTR("{\"eco\":%s,\"turbo\":%s,\"sleep\":%s,\"freeze_protection\":%s,\"fahrenheit\":%s,"
                        "\"beeper\":%s"),
           jsonBool(st_.preset == MP_ECO), jsonBool(st_.preset == MP_TURBO), jsonBool(st_.preset == MP_SLEEP),
           jsonBool(st_.preset == MP_FREEZE_PROTECTION), jsonBool(fahrenheit()), jsonBool(beeper_));
    if (caps_.activeClean && val_[PI_CLEAN] >= 0)
      append(buf, n, PSTR(",\"self_clean\":%s"), jsonBool(val_[PI_CLEAN] == 1));
    if (caps_.breezeAway && val_[PI_BREEZE] >= 0)
      append(buf, n, PSTR(",\"breeze_away\":%s"), jsonBool(val_[PI_BREEZE] == 1));
    if (caps_.anion) append(buf, n, PSTR(",\"ionizer\":%s"), jsonBool(ionizer()));
    if (caps_.swingAngleV && val_[PI_ANGLE_V] >= 0)
      append(buf, n, PSTR(",\"swing_angle_v\":%d"), static_cast<int>(val_[PI_ANGLE_V]));
    if (caps_.swingAngleH && val_[PI_ANGLE_H] >= 0)
      append(buf, n, PSTR(",\"swing_angle_h\":%d"), static_cast<int>(val_[PI_ANGLE_H]));
#ifdef MSB_TELEMETRY
    if (caps_.freshAir && val_[PI_FRESH] >= 0)
      append(buf, n, PSTR(",\"fresh_air\":%d"), static_cast<int>(val_[PI_FRESH]));
    if (caps_.jetCool && val_[PI_JET] >= 0) append(buf, n, PSTR(",\"jet_cool\":%s"), jsonBool(val_[PI_JET] == 1));
    if (caps_.outdoorSilent && val_[PI_SILENT] >= 0)
      append(buf, n, PSTR(",\"outdoor_silent\":%s"), jsonBool(val_[PI_SILENT] == 1));
    if (caps_.ieco && val_[PI_IECO] >= 0) append(buf, n, PSTR(",\"ieco\":%s"), jsonBool(val_[PI_IECO] == 1));
    if (caps_.gear && val_[PI_GEAR] >= 0) append(buf, n, PSTR(",\"gear\":%d"), static_cast<int>(val_[PI_GEAR]));
#endif
    if (lastError_[0]) append(buf, n, PSTR(",\"last_error\":\"%s\""), lastError_);
    append(buf, n, PSTR("%s"), "}");
    out = buf;
  }

  bool extraReadOnly(const char *key) const override { return !strcmp_P(key, PSTR("self_clean")); }

  // The keys applyExtra() takes. Whether the mode allows a preset is judged when it is set. The keys of the unit's
  // optional functions are answered always, with available false until the unit has reported the function.
  bool extraInfo(const char *key, ExtraInfo &out) const override {
    for (const char *k : {"eco", "turbo", "sleep", "freeze_protection", "fahrenheit", "beeper"}) {
      if (strcmp(key, k)) continue;
      extraSwitch(out);
      if (!strcmp(key, "fahrenheit"))  // StatusData.h:116 has the setter; AirConditioner.cpp never calls it
        out.help = PSTR("Not tried on hardware: the bit is from the protocol header, the reference control code never "
                        "writes it.");
      return true;
    }
    if (!strcmp_P(key, PSTR("breeze_away"))) {
      extraSwitch(out, caps_.breezeAway);
      out.help = PSTR("Aims the louvers so the air does not blow straight at people. Cool, dry and fan only.");
      return true;
    }
    if (!strcmp_P(key, PSTR("ionizer"))) { extraSwitch(out, caps_.anion); return true; }
#ifdef MSB_TELEMETRY
    if (!strcmp_P(key, PSTR("jet_cool"))) { extraSwitch(out, caps_.jetCool); return true; }
    if (!strcmp_P(key, PSTR("outdoor_silent"))) { extraSwitch(out, caps_.outdoorSilent != 0); return true; }
    if (!strcmp_P(key, PSTR("ieco"))) { extraSwitch(out, caps_.ieco); return true; }
    if (!strcmp_P(key, PSTR("fresh_air"))) {
      static const char F0[] PROGMEM = "0", F40[] PROGMEM = "40", F60[] PROGMEM = "60", F80[] PROGMEM = "80",
                        F100[] PROGMEM = "100";
      static const char N0[] PROGMEM = "Off", N40[] PROGMEM = "Low", N60[] PROGMEM = "Medium", N80[] PROGMEM = "High",
                        N100[] PROGMEM = "Boost";
      static const char *const SPEEDS[] PROGMEM = {F0, F40, F60, F80, F100, nullptr};
      static const char *const SPEED_NAMES[] PROGMEM = {N0, N40, N60, N80, N100, nullptr};
      out = ExtraInfo{EX_CHOICE, 0, 0, 0, SPEEDS, SPEED_NAMES, "", caps_.freshAir, nullptr};
      return true;
    }
    if (!strcmp_P(key, PSTR("gear"))) {
      // The level in percent; 100 is no limit and reads "Off". Capability value 1 has two further levels, 2 and 3 five
      // (msmart-ng command.py:672-677).
      static const char P100[] PROGMEM = "100", P80[] PROGMEM = "80", P75[] PROGMEM = "75", P60[] PROGMEM = "60",
                        P50[] PROGMEM = "50", P40[] PROGMEM = "40", P20[] PROGMEM = "20", P1[] PROGMEM = "1";
      static const char P_OFF[] PROGMEM = "Off";
      static const char *const TWO[] PROGMEM = {P100, P75, P50, nullptr};
      static const char *const TWO_NAMES[] PROGMEM = {P_OFF, P75, P50, nullptr};
      static const char *const FIVE[] PROGMEM = {P100, P80, P60, P40, P20, P1, nullptr};
      static const char *const FIVE_NAMES[] PROGMEM = {P_OFF, P80, P60, P40, P20, P1, nullptr};
      const bool two = caps_.gear == 1;
      out = ExtraInfo{EX_CHOICE, 0, 0, 0, two ? TWO : FIVE, two ? TWO_NAMES : FIVE_NAMES, "", caps_.gear != 0, nullptr};
      return true;
    }
#endif
    const bool vertical = !strcmp_P(key, PSTR("swing_angle_v"));
    if (!vertical && strcmp_P(key, PSTR("swing_angle_h"))) return false;
    // The writable positions (anglePosition above): 0 is a reading only and is not offered.
    static const char V1[] PROGMEM = "1", V25[] PROGMEM = "25", V50[] PROGMEM = "50", V75[] PROGMEM = "75",
                      V100[] PROGMEM = "100";
    static const char L1[] PROGMEM = "1 %", L25[] PROGMEM = "25 %", L50[] PROGMEM = "50 %", L75[] PROGMEM = "75 %",
                      L100[] PROGMEM = "100 %";
    static const char *const ANGLES[] PROGMEM = {V1, V25, V50, V75, V100, nullptr};
    static const char *const ANGLE_NAMES[] PROGMEM = {L1, L25, L50, L75, L100, nullptr};
    out = ExtraInfo{EX_CHOICE, 0, 0, 0, ANGLES, ANGLE_NAMES, "",
                    vertical ? caps_.swingAngleV : caps_.swingAngleH, nullptr};
    return true;
  }

  // eco / turbo / sleep / freeze_protection on or off. On selects that preset (presets are exclusive,
  // StatusData.cpp:74-97) if the mode allows it (AirConditioner.cpp:22-39; freeze protection: heat only); off clears
  // it if it is the selected one. fahrenheit switches the unit's Fahrenheit display (StatusData.h:116). beeper says
  // whether the unit beeps on the set frames sent from now on (StatusData.h:110-113); it sends nothing by itself and
  // starts off after a restart. breeze_away, the swing angles and the further controls (fresh_air, jet_cool,
  // outdoor_silent, ieco, gear) go out as B0 property frames, the ionizer as a bit of the next set frame.
  bool applyExtra(const String &key, const String &val, String &err) override {
    if (silenced(err)) return false;
    const char *k = key.c_str();
    uint8_t p = MP_NONE;
    const bool isFahrenheit = !strcmp(k, "fahrenheit");
    const bool isBeeper = !strcmp(k, "beeper");
    if (!strcmp_P(k, PSTR("breeze_away"))) return applyBreezeAway(val.c_str(), err);
    if (!strcmp_P(k, PSTR("swing_angle_v"))) return applyAngle(PI_ANGLE_V, val.c_str(), err);
    if (!strcmp_P(k, PSTR("swing_angle_h"))) return applyAngle(PI_ANGLE_H, val.c_str(), err);
#ifdef MSB_TELEMETRY
    for (uint8_t i = PI_FRESH; i < PI_COUNT; i++)
      if (!strcmp_P(k, propKey(i))) return applyFurther(i, val.c_str(), err);
#endif
    const bool isIonizer = !strcmp_P(k, PSTR("ionizer"));
    if (!strcmp(k, "eco")) p = MP_ECO;
    else if (!strcmp(k, "turbo")) p = MP_TURBO;
    else if (!strcmp(k, "sleep")) p = MP_SLEEP;
    else if (!strcmp(k, "freeze_protection")) p = MP_FREEZE_PROTECTION;
    else if (!isFahrenheit && !isBeeper && !isIonizer) { err = F("unknown key"); return false; }
    int on = parseSwitch(val.c_str());
    if (on < 0) { err = F("bad value"); return false; }
    if (!ready(err)) return false;
    // The beeper choice sends nothing, so a start that is on the wire does not stand in its way.
    if (refusedWhileCleaning() && (!isBeeper || cleaning())) {
      err = F("cleaning: only power on is accepted");
      return false;
    }
    if (isIonizer && !caps_.anion) { err = F("not supported"); return false; }
    if (isFahrenheit || isBeeper || isIonizer) {
      if (isBeeper) {
        beeper_ = on == 1;
        took(keyBit(AK_BEEPER));
      } else if (isIonizer) {
        pending_.ionizer = static_cast<int8_t>(on);
        accept(keyBit(AK_IONIZER));
      } else {
        pending_.fahrenheit = static_cast<int8_t>(on);
        accept(keyBit(AK_FAHRENHEIT));
      }
      lastError_[0] = '\0';
      return true;
    }
    // Judged on the settings the unit will have once everything sent and queued has taken effect.
    Setting next = planned(expected());
    if (on) {
      if (!presetAllowed(next.mode, p)) { err = F("not allowed in this mode"); return false; }
      // The presets exclude each other: a queued other one is never sent.
      if (pending_.preset > MP_NONE && pending_.preset != p) replace(presetKey(pending_.preset));
      pending_.preset = p;
    } else if (pending_.preset == p || (pending_.preset == -1 && next.preset == p)) {
      // Off for the unit's preset while another one waits queues nothing: that one stays queued.
      pending_.preset = MP_NONE;
    } else {
      // Off for a preset that is not selected: nothing is queued, so there is nothing that can fail.
      took(presetKey(p));
      lastError_[0] = '\0';
      return true;
    }
    accept(presetKey(p));
    if (on) supersede();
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
    int8_t ionizer;     // 0 / 1, -1 = leave
    int16_t rawFan;       // the unit's own bytes, for a restore; -1 = leave
    int16_t rawSwing;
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

  static KeyMask presetKey(int8_t preset) {
    switch (preset) {
      case MP_SLEEP: return keyBit(AK_SLEEP);
      case MP_TURBO: return keyBit(AK_TURBO);
      case MP_ECO: return keyBit(AK_ECO);
      default: return keyBit(AK_FREEZE_PROTECTION);
    }
  }
  // The keys of the properties of mask; the self clean has none.
  static KeyMask propKeys(PropMask mask) {
    KeyMask keys = ((mask & propBit(PI_BREEZE)) ? keyBit(AK_BREEZE_AWAY) : 0) |
                   ((mask & propBit(PI_ANGLE_V)) ? keyBit(AK_SWING_ANGLE_V) : 0) |
                   ((mask & propBit(PI_ANGLE_H)) ? keyBit(AK_SWING_ANGLE_H) : 0);
#ifdef MSB_TELEMETRY
    if (mask & propBit(PI_FRESH)) keys |= keyBit(AK_FRESH_AIR);
    if (mask & propBit(PI_JET)) keys |= keyBit(AK_JET_COOL);
    if (mask & propBit(PI_SILENT)) keys |= keyBit(AK_OUTDOOR_SILENT);
    if (mask & propBit(PI_IECO)) keys |= keyBit(AK_IECO);
    if (mask & propBit(PI_GEAR)) keys |= keyBit(AK_GEAR);
#endif
    return keys;
  }
  // The properties that wait to be written.
  PropMask wantMask() const {
    PropMask m = 0;
    for (uint8_t i = 0; i < PI_COUNT; i++)
      if (want_[i] >= 0) m |= propBit(i);
    return m;
  }
  // A set command for keys was taken: it is queued, and what failed before for these settings is over.
  void accept(KeyMask keys) {
    took(keys);
    queuedKeys_ |= keys;
  }
  // A newer command for these settings: what failed before for them is over.
  void took(KeyMask keys) {
    failed_ &= ~keys;
    replaced_ &= ~keys;
  }
  // A later command turned these waiting settings off or overwrote them.
  void replace(KeyMask keys) {
    failed_ |= keys;
    replaced_ |= keys;
    queuedKeys_ &= ~keys;
  }
  // A queued mode or preset rules out waiting settings at once, whatever the unit's state: a preset the new mode does
  // not have (PRESET_MODES), fan and swing of a mode off, a fan speed but auto beside auto mode or a preset
  // (AirConditioner.cpp:63-67), and the property writes the new mode does not take.
  void supersede() {
    const int8_t mode = pending_.mode;
    const bool off = mode == CL_OFF;
    KeyMask gone = 0;
    if (mode != -1 && pending_.preset > MP_NONE && !presetAllowed(rawMode(mode), pending_.preset)) {
      gone = presetKey(pending_.preset);
      pending_.preset = -1;
    }
    if (pending_.fan != -1 && (off || (pending_.fan != CF_AUTO && (mode == CL_AUTO || pending_.preset > MP_NONE)))) {
      gone |= keyBit(AK_FAN);
      pending_.fan = -1;
    }
    if (off && pending_.swing != -1) {
      gone |= keyBit(AK_SWING);
      pending_.swing = -1;
    }
    PropMask mask = off ? wantMask() & static_cast<PropMask>(~propBit(PI_CLEAN))
                       : mode != -1 && !breezeMode(rawMode(mode)) ? wantMask() & propBit(PI_BREEZE) : 0;
    replace(gone | propKeys(mask));
    for (uint8_t i = 0; mask; i++, mask >>= 1)
      if (mask & 1) want_[i] = -1;
    if (!writeWaiting()) propQueued_ = 0;
  }
  // Everything queued and everything on the wire will not be confirmed.
  void dropKeys() {
    failed_ |= queuedKeys_ | propKeys(wantMask());
    if (sendControl_) failed_ |= sentKeys_;
    if (waiting_ && req_.kind == RQ_PROP && req_.type == MIDEA_T_CONTROL) failed_ |= propKeys(wireMask_);
  }

  // The Fahrenheit display bit of the last status.
  bool fahrenheit() const { return (st_.raw[MIDEA_RAW_FAHRENHEIT_AT] & MIDEA_RAW_FAHRENHEIT_BIT) != 0; }

  // The ionizer bit of the last status.
  bool ionizer() const { return (st_.raw[MIDEA_RAW_ANION_AT] & MIDEA_RAW_ANION_BIT) != 0; }

  // Append to the extras document; n never passes the end of buf, whatever the text needs.
  template <typename... Args>
  static void append(char (&buf)[MIDEA_EXTRAS_MAX], size_t &n, PGM_P format, Args... args) {
    int wrote = snprintf_P(buf + n, sizeof(buf) - n, format, args...);
    if (wrote > 0) n += static_cast<size_t>(wrote);
    if (n > sizeof(buf) - 1) n = sizeof(buf) - 1;
  }

  // ---- Properties (B0 / B1).
  // Self clean runs: the unit's own 0x0039 reads nonzero.
  bool cleaning() const { return caps_.activeClean && val_[PI_CLEAN] == 1; }
  // Running, or the start is on the wire.
  bool busyCleaning() const { return cleaning() || cleanOnWire(); }
  // A setting beside a queued switch-on of the same command (mode and preset together) is taken.
  bool refusedWhileCleaning() const { return busyCleaning() && pending_.mode <= CL_OFF; }
  PropMask supported() const {
    PropMask m = static_cast<PropMask>((caps_.activeClean ? propBit(PI_CLEAN) : 0) |
                                       (caps_.breezeAway ? propBit(PI_BREEZE) : 0) |
                                       (caps_.swingAngleV ? propBit(PI_ANGLE_V) : 0) |
                                       (caps_.swingAngleH ? propBit(PI_ANGLE_H) : 0));
#ifdef MSB_TELEMETRY
    if (caps_.freshAir) m |= propBit(PI_FRESH);
    if (caps_.jetCool) m |= propBit(PI_JET);
    if (caps_.outdoorSilent) m |= propBit(PI_SILENT);
    if (caps_.ieco) m |= propBit(PI_IECO);
    if (caps_.gear) m |= propBit(PI_GEAR);
#endif
    return m;
  }
  bool writeWaiting() const {
    for (int16_t w : want_)
      if (w >= 0) return true;
    return false;
  }
  bool cleanOnWire() const {
    return waiting_ && req_.kind == RQ_PROP && req_.type == MIDEA_T_CONTROL && (wireMask_ & propBit(PI_CLEAN));
  }
  void clearWrites() {
    for (int16_t &w : want_) w = -1;
    propQueued_ = 0;
  }
  // Nothing is known about the properties: all are read again, self clean first.
  void forgetProperties() {
    for (int16_t &v : val_) v = -1;
    due_ = PROP_ALL;
    unread_ = PROP_ALL;
    cleanMisses_ = 0;
    lag_ = 0;
    readBack_ = false;
#ifdef MSB_TELEMETRY
    freshSpeed_ = 0;
    iecoNumber_ = 0;
#endif
  }
  // A self clean that has not gone out ends with why.
  void cancelClean(CleanSend why) {
    if (want_[PI_CLEAN] < 0) return;
    want_[PI_CLEAN] = -1;
    if (!writeWaiting()) propQueued_ = 0;
    cleanSend_ = why;
  }
  // End everything about property writes, because nothing may or can be sent any more. A start that is on the wire has
  // gone out; a queued one ends with why.
  void dropPropertyRequests(CleanSend why) {
    if (cleanOnWire()) cleanSend_ = CSEND_SENT;
    cancelClean(why);
    clearWrites();
    size_t kept = 0;
    for (size_t i = 0; i < qLen_; i++) {
      if (queue_[i].kind != RQ_PROP) queue_[kept++] = queue_[i];
    }
    qLen_ = kept;
    if (waiting_ && req_.kind == RQ_PROP) waiting_ = false;
#ifdef MSB_TELEMETRY
    // A group query on the wire is given up with them. It is never queued as one (buildRead).
    if (waiting_ && req_.kind == RQ_GROUP) waiting_ = false;
#endif
    readBack_ = false;
    lag_ = 0;
  }

  // Whether the next idle request is a property frame instead of a status poll. The read after a write follows at once;
  // else a status poll comes between any two property frames, so that they never displace the polls.
  bool propertyTurn() const {
    if (readBack_) return true;
    if (statusOwed_) return false;
    if (writeWaiting() || (due_ & supported())) return true;
#ifdef MSB_TELEMETRY
    return (supported() || anyGroupAsked()) && polls_ >= PROP_EVERY;
#else
    return supported() && polls_ >= PROP_EVERY;
#endif
  }

#ifdef MSB_TELEMETRY
  // Whether group i of MIDEA_GROUPS is asked: only after a status on this link and once the capability request is
  // answered or given up, not once it has missed GROUP_MISSES answers in a row, and not while a self clean runs (every
  // property slot then reads 0x0039).
  bool groupAsked(uint8_t i) const {
    return fresh_ && (capsAnswered_ || capsGivenUp_) && groupMiss_[i] < GROUP_MISSES && !cleaning();
  }
  bool anyGroupAsked() const {
    for (uint8_t i = 0; i < MIDEA_GROUP_COUNT; i++)
      if (groupAsked(i)) return true;
    return false;
  }
  // A group's values are left out when three of its rounds have passed without an answer. A round is one slot for each
  // property and group, a slot the status polls and the request that takes their place; the last query has its wait.
  // At least four properties are counted, else as many as the unit has.
  uint32_t groupStaleMs() const {
    uint32_t properties = 0;
    for (PropMask m = supported(); m; m >>= 1) properties += m & 1;
    if (properties < 4) properties = 4;
    return 3UL * (properties + MIDEA_GROUP_COUNT) * (PROP_EVERY + 1) * PERIOD_MS + TIMEOUT_MS;
  }
  void forgetGroups() {
    for (uint8_t i = 0; i < MIDEA_GROUP_COUNT; i++) {
      groupValid_[i] = false;
      groupMiss_[i] = 0;
    }
  }
  void expireGroups(uint32_t now) {
    for (uint8_t i = 0; i < MIDEA_GROUP_COUNT; i++)
      if (groupValid_[i] && now - groupMs_[i] > groupStaleMs()) groupValid_[i] = false;
    if (now - neutral_.ms > groupStaleMs()) neutral_.errorKnown = false;  // the status error code ages the same way
  }
  void groupUnanswered() {
    if (++groupMiss_[wireGroup_] >= GROUP_MISSES) groupValid_[wireGroup_] = false;
  }
  // The reply to the group query on the wire; false if rx_ holds something else.
  bool takeGroup(uint32_t now) {
    if (!mideaParseGroupReply(rx_, rxLen_, MIDEA_GROUPS[wireGroup_], group_)) return false;
    groupValid_[wireGroup_] = true;
    groupMs_[wireGroup_] = now;
    groupMiss_[wireGroup_] = 0;
    return true;
  }
#endif

  // Fill req_ for a property turn: the waiting writes as one B0 frame, else one B1 query or, in a routine slot, a group
  // query. sends receives how often it may be sent. False if there is nothing to send after all.
  bool buildProperty(uint8_t &sends) {
#ifdef MSB_TELEMETRY
    const bool routine = polls_ >= PROP_EVERY;
#else
    const bool routine = false;  // no groups are asked
#endif
    statusOwed_ = true;
    polls_ = 0;
    const bool readBack = readBack_;
    readBack_ = false;
    if (!readBack && buildWrite(sends)) return true;
    return buildRead(sends, routine);
  }

  // A set frame is queued, on the wire or about to be built.
  bool setUnderWay() const {
    if (sendControl_ || hasPending()) return true;
    for (size_t i = 0; i < qLen_; i++)
      if (queue_[i].kind == RQ_PLAIN && queue_[i].type == MIDEA_T_CONTROL) return true;
    return false;
  }

  // A property with a value of one byte.
  static MideaProp oneByte(uint16_t id, uint8_t value) {
#ifdef MSB_TELEMETRY
    return MideaProp{id, 1, {value}};
#else
    return MideaProp{id, value};
#endif
  }
  // The entry that writes what waits for property i.
  MideaProp propFor(uint8_t i) const {
    const int16_t w = want_[i];
    if (i == PI_BREEZE) return oneByte(PROP_IDS[i], w ? BREEZE_RAW_ON : BREEZE_RAW_OFF);
#ifdef MSB_TELEMETRY
    // Fresh air: power, speed, FF (msmart-ng command.py:171-173); off goes with the speed last read.
    if (i == PI_FRESH)
      return MideaProp{PROP_IDS[i], 3, {static_cast<uint8_t>(w ? 1 : 0),
                                        w ? static_cast<uint8_t>(w) : freshSpeed_, 0xFF}};
    if (i == PI_JET) return oneByte(PROP_IDS[i], w ? 1 : 0);
    if (i == PI_SILENT) return oneByte(PROP_IDS[i], w ? caps_.outdoorSilent : 0);
    // iECO: frame 0, the number last read, the switch, ten 00 bytes (msmart-ng command.py:174-176).
    if (i == PI_IECO) return MideaProp{PROP_IDS[i], 13, {0, iecoNumber_, static_cast<uint8_t>(w ? 1 : 0)}};
#endif
    return oneByte(PROP_IDS[i], static_cast<uint8_t>(w));  // a swing angle, the gear level
  }

  // The B0 frame of the waiting writes. Each is judged again on the state of now; one that the unit's state no longer
  // allows is dropped with its reason. msmart-ng appends the buzzer property to every B0 write (device.py:840-841).
  bool buildWrite(uint8_t &sends) {
    MideaProp props[PI_COUNT + 1];
    size_t n = 0;
    PropMask mask = 0;
    const bool off = currentMode() == MM_OFF;
    if (want_[PI_CLEAN] >= 0) {
      if (cleaning()) {
        cancelClean(CSEND_RUNNING);
      } else if (!setUnderWay() && !(val_[PI_CLEAN] < 0 && (due_ & propBit(PI_CLEAN))) &&
                 !(wantMask() & static_cast<PropMask>(~propBit(PI_CLEAN)))) {
        // Not ahead of a set frame or in one frame with another setting (the start switches the unit off), and not
        // before 0x0039 has been asked once.
        props[n++] = oneByte(MIDEA_PROP_SELF_CLEAN, 1);
        mask = propBit(PI_CLEAN);
        want_[PI_CLEAN] = -1;
      }
    }
    PropMask skipped = 0;
#ifdef MSB_TELEMETRY
    // The data bytes used: B0 and the count, the message id and the CRC-8, and the buzzer entry that ends the frame.
    size_t used = 2 + 2 + 4;
#endif
    // A set frame that switches the unit on has not shown in a status yet: the writes wait for it.
    const bool switching = off && (switchOn_ || (pending_.mode != -1 && rawMode(pending_.mode) != MM_OFF));
    for (uint8_t i = PI_BREEZE; i < PI_COUNT; i++) {
      if (want_[i] < 0 || switching) continue;
      // Breeze away on goes in a frame after the swing angles: whether an angle write ends it is untested.
      if (i == PI_BREEZE && want_[i] == 1 && (want_[PI_ANGLE_V] >= 0 || want_[PI_ANGLE_H] >= 0)) continue;
      // Switched on while 0x0039 still reads 1: the write waits for the read that is due.
      if (cleaning() && !off && (due_ & propBit(PI_CLEAN))) continue;
      bool allowed = !cleaning() && !off && (i != PI_BREEZE || breezeMode(currentMode()));
#ifdef MSB_TELEMETRY
      if (i == PI_IECO && want_[i] == 1) allowed = allowed && iecoMode(currentMode());
#endif
      if (allowed) {
        const MideaProp p = propFor(i);
#ifdef MSB_TELEMETRY
        // What does not fit beside the others waits, with its command number, for a following frame.
        if (used + 3 + p.len > MIDEA_PROP_DATA_MAX) continue;
        used += 3 + p.len;
#endif
        props[n++] = p;
        mask |= propBit(i);
      } else {
        skipped |= propBit(i);
        failed_ |= propKeys(propBit(i));
      }
      want_[i] = -1;
    }
    if (skipped) {
      // A write of this batch that was refused or unanswered stays named (a breeze away held back behind the angles).
      const bool failed = !strncmp_P(lastError_, PSTR("unit refused "), 13) ||
                          !strncmp_P(lastError_, PSTR("no reply to "), 12);
      refusedText(PSTR("%s not sent"), skipped, failed);
    }
    const uint16_t number = propQueued_;
    if (!writeWaiting()) propQueued_ = 0;  // else what is held back keeps the number
    if (!n) return false;
    props[n++] = oneByte(MIDEA_PROP_BUZZER, beeper_ ? 1 : 0);
    uint8_t f[MIDEA_FRAME_MAX];
    fromFrame(req_, f, mideaBuildPropertySet(f, msgId_++, 0, props, n), true, false);
    req_.kind = RQ_PROP;
    wireMask_ = mask;
    wireSkipped_ = skipped;
    propWire_ = number;
    due_ |= mask;  // read back whatever the answer says
    lag_ &= static_cast<PropMask>(~mask);
    // A self clean start is never sent twice.
    sends = (mask & propBit(PI_CLEAN)) ? 1 : ATTEMPTS;
    return true;
  }

  // One query: the property that is due, self clean first; else the routine read. Routine reads go round the supported
  // properties (only 0x0039 while it reads nonzero) and, in a routine slot, the groups. Sent once: it is asked again
  // in a later slot.
  bool buildRead(uint8_t &sends, bool routine) {
    const PropMask have = supported();
    uint8_t ix = PI_COUNT;
    for (uint8_t i = 0; i < PI_COUNT && ix == PI_COUNT; i++)
      if (due_ & have & propBit(i)) ix = i;
#ifdef MSB_TELEMETRY
    const uint8_t round = PI_COUNT + MIDEA_GROUP_COUNT;  // the properties, then the groups
    for (uint8_t k = 0; k < round && ix == PI_COUNT; k++) {
      const uint8_t i = static_cast<uint8_t>((nextRead_ + k) % round);
      if (i < PI_COUNT ? (cleaning() ? i == PI_CLEAN : (have & propBit(i)) != 0)
                       : routine && groupAsked(i - PI_COUNT)) {
        nextRead_ = static_cast<uint8_t>((i + 1) % round);
        if (i >= PI_COUNT) return buildGroup(i - PI_COUNT, sends);
        ix = i;
      }
    }
#else
    (void)routine;
    if (ix == PI_COUNT && cleaning()) ix = PI_CLEAN;
    for (uint8_t k = 0; k < PI_COUNT && ix == PI_COUNT; k++) {
      const uint8_t i = static_cast<uint8_t>((nextRead_ + k) % PI_COUNT);
      if (have & propBit(i)) {
        ix = i;
        nextRead_ = static_cast<uint8_t>((i + 1) % PI_COUNT);
      }
    }
#endif
    if (ix == PI_COUNT) return false;
    due_ &= static_cast<PropMask>(~propBit(ix));
    uint8_t f[MIDEA_FRAME_MAX];
    fromFrame(req_, f, mideaBuildPropertyQuery(f, msgId_++, 0, PROP_IDS[ix]), true, false);
    req_.kind = RQ_PROP;
    wireMask_ = propBit(ix);
    sends = 1;
    return true;
  }

#ifdef MSB_TELEMETRY
  // req_ becomes the query for group i of MIDEA_GROUPS.
  bool buildGroup(uint8_t i, uint8_t &sends) {
    uint8_t f[MIDEA_FRAME_MAX];
    fromFrame(req_, f, mideaBuildGroupQuery(f, msgId_++, 0, MIDEA_GROUPS[i]), true, false);
    req_.kind = RQ_GROUP;
    wireGroup_ = i;
    sends = 1;
    return true;
  }
#endif

  // The property frame on the wire has had all its sends without an answer. Values keep what they were.
  void propertyUnanswered() {
    unread_ &= static_cast<PropMask>(~wireMask_);
    if (req_.type != MIDEA_T_CONTROL) {
      if ((wireMask_ & propBit(PI_CLEAN)) && ++cleanMisses_ >= CLEAN_READ_MISSES) val_[PI_CLEAN] = -1;
      return;
    }
    readBack_ = true;
    if (wireMask_ & propBit(PI_CLEAN)) {
      cleanSend_ = CSEND_SENT;  // the frame did go out; 0x0039 is read next
      return;
    }
    writeFailed(PSTR("no reply to %s"), wireMask_);
  }

  // The write on the wire failed for the properties of mask. What its build left out is still named after it, unless a
  // command accepted since has cleared last_error.
  void writeFailed(PGM_P format, PropMask mask) {
    failed_ |= propKeys(mask & static_cast<PropMask>(~wantMask()));  // a newer value that waits is not failed
    const bool left = wireSkipped_ && lastError_[0];
#ifdef MSB_TELEMETRY
    // Room stays for what the build left out: "; ... not sent" at least.
    refusedText(format, mask, false, left ? 14 : 0);
#else
    refusedText(format, mask);
#endif
    if (left) refusedText(PSTR("%s not sent"), wireSkipped_, true);
  }

#ifdef MSB_TELEMETRY
  // last_error naming the properties of mask, separated by ", "; unchanged for an empty mask. add: after the text that
  // is there, behind "; ". Only whole names go in: a list that does not fit ends with ", ..." ("error_keys" has every
  // name), and where not even "..." fits the text stays as it is. keep: characters left free at the end.
  void refusedText(PGM_P format, PropMask mask, bool add = false, size_t keep = 0) {
    size_t at = add ? strlen(lastError_) : 0;
    const size_t used = at + (add ? 2 : 0) + strlen_P(format) - 2 + keep;  // 2: the "%s" of format
    if (used >= sizeof(lastError_) - 1) return;
    const size_t room = sizeof(lastError_) - 1 - used;
    char keys[MIDEA_ERROR_MAX] = "";
    size_t n = 0;
    for (uint8_t i = 0; i < PI_COUNT; i++) {
      if (!(mask & propBit(i))) continue;
      char key[16];
      strncpy_P(key, propKey(i), sizeof(key) - 1);
      key[sizeof(key) - 1] = '\0';
      const size_t lead = n ? 2 : 0;
      const size_t tail = (mask >> (i + 1)) ? 5 : 0;  // ", ..." has to fit behind it while others follow
      if (n + lead + strlen(key) + tail > room) {
        if (n + lead + 3 <= room) n += snprintf_P(keys + n, sizeof(keys) - n, PSTR("%s..."), n ? ", " : "");
        break;
      }
      n += snprintf_P(keys + n, sizeof(keys) - n, PSTR("%s%s"), n ? ", " : "", key);
    }
    if (!n) return;
    if (add) at += snprintf_P(lastError_ + at, sizeof(lastError_) - at, PSTR("; "));
    snprintf_P(lastError_ + at, sizeof(lastError_) - at, format, keys);
  }
#else

  // last_error naming every property of mask, separated by ", "; unchanged for an empty mask. add: after the text
  // that is there, behind "; ". The longest such pair of the four keys is under MIDEA_ERROR_MAX.
  void refusedText(PGM_P format, PropMask mask, bool add = false) {
    char keys[64] = "";  // the four keys and their separators are 53 characters
    size_t n = 0;
    for (uint8_t i = 0; i < PI_COUNT; i++) {
      if (!(mask & propBit(i))) continue;
      char key[16];
      strncpy_P(key, propKey(i), sizeof(key) - 1);
      key[sizeof(key) - 1] = '\0';
      n += snprintf_P(keys + n, sizeof(keys) - n, PSTR("%s%s"), n ? ", " : "", key);
    }
    if (!n) return;
    size_t at = add ? strlen(lastError_) : 0;
    if (add && at + 2 < sizeof(lastError_)) at += snprintf_P(lastError_ + at, sizeof(lastError_) - at, PSTR("; "));
    snprintf_P(lastError_ + at, sizeof(lastError_) - at, format, keys);
  }
#endif

  // A value as a reply names it: self clean on when nonzero (msmart-ng command.py:141-142), breeze away on at 02
  // (command.py:143-144), a swing angle as it is.
  static int16_t propValue(uint8_t ix, uint8_t raw) {
    if (ix == PI_CLEAN) return raw ? 1 : 0;
    if (ix == PI_BREEZE) return raw == BREEZE_RAW_ON ? 1 : 0;
    return raw;
  }

  // Whether an entry that is not refused names a value, what that value is, and what else of it is kept. Fresh air is
  // power and speed, its value the speed and 0 while off; iECO is number and switch, its value the switch. Jet cool
  // and the quiet outdoor unit are on when nonzero (msmart-ng command.py:141-158).
  static bool hasValue(uint8_t ix, const MideaPropEntry &e) {
#ifdef MSB_TELEMETRY
    if (ix == PI_FRESH || ix == PI_IECO) return e.len >= 2;
#endif
    (void)ix;
    return e.len != 0;
  }
  static int16_t entryValue(uint8_t ix, const MideaPropEntry &e) {
#ifdef MSB_TELEMETRY
    if (ix == PI_FRESH) return e.value ? e.value2 : 0;
    if (ix == PI_IECO) return e.value2 ? 1 : 0;
    if (ix == PI_JET || ix == PI_SILENT) return e.value ? 1 : 0;
#endif
    return propValue(ix, e.value);
  }
  void keepEntry(uint8_t ix, const MideaPropEntry &e) {
#ifdef MSB_TELEMETRY
    if (ix == PI_FRESH) freshSpeed_ = e.value2;
    if (ix == PI_IECO) iecoNumber_ = e.value;
#else
    (void)ix;
    (void)e;
#endif
  }

  // The reply to the property frame on the wire; false if rx_ holds something else. A B1 reply has to name the queried
  // id (or nothing at all), a B0 reply answers the write.
  // A B0 reply is matched by the property ids it names: that the unit repeats the request's message id is not known
  // from any capture or source, so it is not compared. A reply to a write that was given up could so be taken for a
  // newer write of the same property only if it came after that newer one had gone out, and between the two lie the
  // rest of the old send's 2 s wait, a property read and a status poll (propertyTurn()), 1 s apart. The read after the
  // write then shows the value the unit holds.
  bool takeProperty() {
    // Our own request coming back late (TX wired to RX) is not its answer: a request has no result bytes.
    if (rxLen_ == static_cast<size_t>(MIDEA_OFS_DATA) + req_.n + 1 && !memcmp(rx_ + MIDEA_OFS_DATA, req_.data, req_.n))
      return false;
    MideaPropEntry e[PI_COUNT + 1];
    size_t count = 0;
    uint8_t kind = 0;
    if (!mideaParsePropertyReply(rx_, rxLen_, e, PI_COUNT + 1, count, kind)) return false;
    if (req_.type == MIDEA_T_CONTROL) {
      if (kind != MIDEA_ID_PROP_SET) return false;
      // A reply that names entries but none of this write is the late reply of an earlier one.
      bool ours = count == 0;
      for (size_t k = 0; k < count; k++)
        for (uint8_t i = 0; i < PI_COUNT; i++)
          ours = ours || (e[k].id == PROP_IDS[i] && (wireMask_ & propBit(i)));
      if (!ours) return false;
      takeWriteReply(e, count);
      return true;
    }
    if (kind != MIDEA_ID_PROP_QUERY) return false;
    for (uint8_t i = 0; i < PI_COUNT; i++) {
      if (!(wireMask_ & propBit(i))) continue;
      if (!rx_[MIDEA_OFS_DATA + 1]) {  // no entry at all: the unit does not have the id
        unread_ &= static_cast<PropMask>(~propBit(i));
        val_[i] = -1;
        return true;
      }
      for (size_t k = 0; k < count; k++) {
        if (e[k].id != PROP_IDS[i]) continue;
        takeReading(i, e[k]);
        return true;
      }
    }
    return false;
  }

  void takeReading(uint8_t i, const MideaPropEntry &e) {
    unread_ &= static_cast<PropMask>(~propBit(i));
    if (i == PI_CLEAN) cleanMisses_ = 0;
    if (e.result & MIDEA_PROP_REFUSED) {
      val_[i] = -1;
      return;
    }
    if (!hasValue(i, e)) return;
    const int16_t v = entryValue(i, e);
    // The first read after a write may still show the old value (midea-local devices/ac/__init__.py:1121-1147): a
    // contradicting one is ignored once and asked again.
    if (lag_ & propBit(i)) {
      lag_ &= static_cast<PropMask>(~propBit(i));
      if (v != val_[i]) {
        due_ |= propBit(i);
        return;
      }
    }
    val_[i] = v;
    keepEntry(i, e);
  }

  void takeWriteReply(const MideaPropEntry *e, size_t count) {
    PropMask refused = 0;
    unread_ &= static_cast<PropMask>(~wireMask_);
    for (size_t k = 0; k < count; k++) {
      for (uint8_t i = 0; i < PI_COUNT; i++) {
        if (e[k].id != PROP_IDS[i] || !(wireMask_ & propBit(i))) continue;
        if (e[k].result & MIDEA_PROP_REFUSED) {
          refused |= propBit(i);
        } else if (hasValue(i, e[k])) {
          val_[i] = entryValue(i, e[k]);
          keepEntry(i, e[k]);
          lag_ |= propBit(i);
        }
      }
    }
    if (refused) writeFailed(PSTR("unit refused %s"), refused);
    if (wireMask_ & propBit(PI_CLEAN)) cleanSend_ = (refused & propBit(PI_CLEAN)) ? CSEND_REFUSED : CSEND_SENT;
    readBack_ = true;
  }

  // Breeze away is offered in cool, dry and fan only: the vendor app's rule for property 0x0042 (T0xAC_00000Q14
  // weex.js, controlPreventStraightWind). Source only, until the hardware test.
  static bool breezeMode(uint8_t mode) { return mode == MM_COOL || mode == MM_DRY || mode == MM_FAN_ONLY; }

  bool applyBreezeAway(const char *v, String &err) {
    const int on = parseSwitch(v);
    if (on < 0) { err = F("bad value"); return false; }
    if (!ready(err)) return false;
    if (refusedWhileCleaning()) { err = F("cleaning: only power on is accepted"); return false; }
    if (!caps_.breezeAway) { err = F("not supported"); return false; }
    if (!breezeMode(planned(expected()).mode)) { err = F("not allowed in this mode"); return false; }
    want_[PI_BREEZE] = static_cast<int16_t>(on);
    propAsked_ = true;
    took(keyBit(AK_BREEZE_AWAY));
    lastError_[0] = '\0';
    return true;
  }

  // 0x0009 / 0x000A = position (midea-local devices/ac/message.py:1216-1234); 1, 25, 50, 75 and 100 were accepted and
  // read back on both axes by the owner's MRCOOL, 0 and vertical 10 were refused (2026-12-28). Swing on then off was
  // seen to return the vertical angle to 0; the horizontal axis was not tried that way, so its text does not say it.
  bool applyAngle(uint8_t ix, const char *v, String &err) {
    char *end = nullptr;
    const long n = strtol(v, &end, 10);
    if (end != v && !*end && n == 0) {
      if (ix == PI_ANGLE_V) err = F("0 is set by the unit; turn swing on and off to return to default");
      else err = F("0 is set by the unit");
      return false;
    }
    if (end == v || *end || !anglePosition(n)) {
      err = F("bad value (1, 25, 50, 75, 100)");
      return false;
    }
    if (!ready(err)) return false;
    if (refusedWhileCleaning()) { err = F("cleaning: only power on is accepted"); return false; }
    if (ix == PI_ANGLE_V ? !caps_.swingAngleV : !caps_.swingAngleH) { err = F("not supported"); return false; }
    if (planned(expected()).mode == MM_OFF) { err = F("no swing angle while off"); return false; }
    want_[ix] = static_cast<int16_t>(n);
    propAsked_ = true;
    took(propKeys(propBit(ix)));
    lastError_[0] = '\0';
    return true;
  }

#ifdef MSB_TELEMETRY
  // The speeds fresh air can be set to, 0 = off (msmart-ng device.py:103-110).
  static bool freshListed(long v) { return v == 0 || v == 40 || v == 60 || v == 80 || v == 100; }
  // The gear levels of this unit (extraInfo()); none without the capability.
  bool gearListed(long v) const {
    if (!caps_.gear) return false;
    if (v == 100) return true;
    if (caps_.gear == 1) return v == 75 || v == 50;
    return v == 80 || v == 60 || v == 40 || v == 20 || v == 1;
  }
  // iECO is not switched on in cool or heat where the capability reply does not name that mode; the other modes are
  // left to the unit.
  bool iecoMode(uint8_t mode) const {
    return (mode != MM_COOL || caps_.iecoCool) && (mode != MM_HEAT || caps_.iecoHeat);
  }

  // Fresh air, jet cool, the quiet outdoor unit, iECO and gear: there once the capability reply has offered them and a
  // read has named the value; none while off.
  bool applyFurther(uint8_t ix, const char *v, String &err) {
    const bool number = ix == PI_FRESH || ix == PI_GEAR;
    long n;
    if (number) {
      char *end = nullptr;
      n = strtol(v, &end, 10);
      if (end == v || *end) { err = F("bad value"); return false; }
    } else {
      n = parseSwitch(v);
      if (n < 0) { err = F("bad value"); return false; }
    }
    if (!ready(err)) return false;
    if (refusedWhileCleaning()) { err = F("cleaning: only power on is accepted"); return false; }
    if (!(supported() & propBit(ix)) || val_[ix] < 0) { err = F("not supported"); return false; }
    if (ix == PI_FRESH && !freshListed(n)) { err = F("bad value (0, 40, 60, 80, 100)"); return false; }
    if (ix == PI_GEAR && !gearListed(n)) {
      if (caps_.gear == 1) err = F("bad value (100, 75, 50)");
      else err = F("bad value (100, 80, 60, 40, 20, 1)");
      return false;
    }
    const uint8_t mode = planned(expected()).mode;
    if (mode == MM_OFF) { err = F("not allowed while off"); return false; }
    if (ix == PI_IECO && n && !iecoMode(mode)) { err = F("not allowed in this mode"); return false; }
    want_[ix] = static_cast<int16_t>(n);
    propAsked_ = true;
    took(propKeys(propBit(ix)));
    lastError_[0] = '\0';
    return true;
  }
#endif

  void updateSilence() {
    bool silent = detecting_ || paused_;
    if (silent && !listenOnly_) {
      dropKeys();
      dropPropertyRequests(CSEND_SILENCED);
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

  void clearPending() { setQueued_ = 0; queuedKeys_ = 0; pending_ = Pending{-1, NAN, -1, -1, -1, -1, -1, -1, -1}; }
  bool hasPending() const {
    return pending_.mode != -1 || !std::isnan(pending_.target) || pending_.fan != -1 || pending_.swing != -1 ||
           pending_.preset != -1 || pending_.fahrenheit != -1 || pending_.ionizer != -1;
  }
  uint8_t currentMode() const { return st_.power ? st_.mode : static_cast<uint8_t>(MM_OFF); }  // StatusData.cpp:40

  void dropLink() {
    heard_ = false;
    fresh_ = false;
    dropKeys();
    clearPending();
    dropPropertyRequests(CSEND_NO_LINK);
    forgetProperties();
#ifdef MSB_TELEMETRY
    forgetGroups();
    neutral_.errorKnown = false;  // read again with the next status
#endif
    abandonSet();
    forgetUnansweredCapabilities();
  }
  // A capability request that has had no complete answer leaves the queue and is asked again after the next status.
  // What was already reported stays.
  void forgetUnansweredCapabilities() {
    if (capsAnswered_) return;
    size_t kept = 0;
    for (size_t i = 0; i < qLen_; i++) {
      if (queue_[i].kind != RQ_CAPS) queue_[kept++] = queue_[i];
    }
    qLen_ = kept;
    if (waiting_ && req_.kind == RQ_CAPS) waiting_ = false;
    capsAsked_ = false;
    capsGivenUp_ = false;
  }

  // Queue the capability request, once. The source queues it at setup, ahead of its first status query
  // (AirConditioner.cpp:11-13); here it waits for the first status, so that only a unit known to answer is asked.
  void askCapabilities() {
    if (capsAsked_ || listenOnly_) return;
    Request r;
    uint8_t f[MIDEA_FRAME_MAX];
    fromFrame(r, f, mideaBuildCapabilityQuery(f, false), true, false);
    r.kind = RQ_CAPS;
    if (!pushBack(r)) return;
    capsAsked_ = true;
    capsGivenUp_ = false;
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
  // nothing of it goes to a unit that stopped answering. Queued notifies and queries stay, and property frames, which
  // dropPropertyRequests() ends.
  void abandonSet() {
    size_t kept = 0;
    for (size_t i = 0; i < qLen_; i++) {
      if (queue_[i].type != MIDEA_T_CONTROL || queue_[i].kind == RQ_PROP) queue_[kept++] = queue_[i];
    }
    qLen_ = kept;
    if (waiting_ && req_.type == MIDEA_T_CONTROL && req_.kind != RQ_PROP) waiting_ = false;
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
    // arrives while it is open is handled below like any other. A property frame is answered only by its B1 / B0 reply.
    if (waiting_ && req_.kind == RQ_CAPS) {
      if (type == req_.type && takeCapabilities(now)) return;
    } else if (waiting_ && req_.kind == RQ_PROP) {
      if (type == req_.type && takeProperty()) {
        waiting_ = false;
        return;
      }
#ifdef MSB_TELEMETRY
    } else if (waiting_ && req_.kind == RQ_GROUP) {
      // Only the reply that names the group asked ends the request (critique S4).
      if (type == req_.type && takeGroup(now)) {
        waiting_ = false;
        return;
      }
#endif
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
    // The unit reports on, or a status poll after the set frame still says off: nothing is waited for any more.
    if (s.power || (!sendControl_ && rx_[MIDEA_OFS_TYPE] == MIDEA_T_QUERY)) switchOn_ = false;
    statusKnown_ = true;
    fresh_ = true;
    uint8_t unknown = 0;
    if (!mideaDecodeStatus(rx_, rxLen_, neutral_, &unknown)) {
      neutral_.valid = false;
#ifdef MSB_TELEMETRY
      neutral_.errorKnown = false;  // nothing of this status went into the neutral state
#endif
    }
    unknownFields += unknown;
    neutral_.ms = now;
    askCapabilities();
    return true;
  }

  // Network frame data with the WiFi state of now (src/Appliance/ApplianceBase.cpp:122-139, 181-186).
  void buildNetwork(Request &r, uint8_t type) {
    const hal::station::Ip a = hal::station::localIp();
    uint8_t ip[4] = {a[0], a[1], a[2], a[3]};
    uint8_t f[MIDEA_FRAME_MAX];
    size_t n = mideaBuildNetwork(f, type, 0, hal::station::isConnected(), mideaSignalLevel(hal::station::rssi()), ip);
    fromFrame(r, f, n, false, false);
  }

  // Keep the data part of a built frame (between the header and CS).
  static void fromFrame(Request &r, const uint8_t *f, size_t n, bool reply, bool endsControl) {
    r.type = f[MIDEA_OFS_TYPE];
    r.n = static_cast<uint8_t>(n - MIDEA_OFS_DATA - 1);
    memcpy(r.data, f + MIDEA_OFS_DATA, r.n);
    r.reply = reply;
    r.endsControl = endsControl;
    r.kind = RQ_PLAIN;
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
      else if (pending_.rawFan != -1) fan = static_cast<uint8_t>(pending_.rawFan);
      if (pending_.swing != -1) swing = rawSwing(pending_.swing);
      else if (pending_.rawSwing != -1) swing = static_cast<uint8_t>(pending_.rawSwing);
    }
    // A queued set point that no longer fits (the limits or the unit's mode changed after it was taken) is not sent;
    // apply() has accepted it by then, so the reason is kept for extrasJson().
    MideaRange range = rangeFor(want.mode);
    bool newTarget = !std::isnan(pending_.target) && inRange(pending_.target, range);
    // A preset queued before a mode that does not have it is left out by planned().
    const char *preset =
        pending_.preset > MP_NONE && want.preset != pending_.preset ? presetNotSent(pending_.preset) : nullptr;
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
    // "last_error" names one of these; "error_keys" names each.
    KeyMask lost = 0;
    if (!std::isnan(pending_.target) && !newTarget) lost |= keyBit(AK_TARGET);
    if (pending_.preset > MP_NONE && want.preset != pending_.preset) lost |= presetKey(pending_.preset);
    if (pending_.fan != -1 && fan != rawFan(pending_.fan)) lost |= keyBit(AK_FAN);
    if (pending_.swing != -1 && swing != rawSwing(pending_.swing)) lost |= keyBit(AK_SWING);
    failed_ |= lost;
    const KeyMask keys = queuedKeys_ & ~lost;
    float target = newTarget ? pending_.target : st_.target;
    const bool wantFahrenheit = pending_.fahrenheit != -1 ? pending_.fahrenheit == 1 : fahrenheit();
    const bool wantIonizer = pending_.ionizer != -1 ? pending_.ionizer == 1 : ionizer();
    setWire_ = setQueued_;
    clearPending();
    bool modeChanged = want.mode != now.mode;
    // This module's rule, not the source's: a mode change without a new set point moves the copied one into the limits
    // of the new mode, so that no set frame carries a mode together with a set point outside its limits.
    if (modeChanged && !newTarget) target = fminf(fmaxf(target, range.min), range.max);
    if (!modeChanged && want.preset == now.preset && fan == st_.fan && swing == st_.swing && target == st_.target &&
        wantFahrenheit == fahrenheit() && wantIonizer == ionizer())
      return;

    MideaSet s;
    memcpy(s.status, st_.raw, sizeof(s.status));
    // A set frame starts from these status bytes; the Fahrenheit bit is changed in the copy (StatusData.h:116).
    if (wantFahrenheit) s.status[MIDEA_RAW_FAHRENHEIT_AT] |= MIDEA_RAW_FAHRENHEIT_BIT;
    else s.status[MIDEA_RAW_FAHRENHEIT_AT] &= static_cast<uint8_t>(~MIDEA_RAW_FAHRENHEIT_BIT);
    if (wantIonizer) s.status[MIDEA_RAW_ANION_AT] |= MIDEA_RAW_ANION_BIT;
    else s.status[MIDEA_RAW_ANION_AT] &= static_cast<uint8_t>(~MIDEA_RAW_ANION_BIT);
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
    sentKeys_ = keys;
    sendControl_ = true;
    switchOn_ = want.mode != MM_OFF && (switchOn_ || now.mode == MM_OFF);
  }

  // Send req_ framed with the current protocol byte. A group query goes with protocol byte 0: those are the frames the
  // MRCOOL was seen to answer (reference/MIDEA_GROUPS.md).
  void sendRequest(uint32_t now) {
    uint8_t f[MIDEA_FRAME_MAX];
#ifdef MSB_TELEMETRY
    const uint8_t proto = req_.kind == RQ_GROUP ? 0 : proto_;
#else
    const uint8_t proto = proto_;
#endif
    size_t n = mideaBuildFrame(f, req_.type, proto, req_.data, req_.n);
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

  // Notify, status query or property turn, capability request and the two frames of one set command fit at once.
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
  bool switchOn_ = false;         // a switch-on was sent and no status has shown its outcome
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
  bool capsGivenUp_ = false;     // the request had all its sends without a complete answer
  MideaCaps caps_ = {};          // what the unit has reported since begin()
  uint8_t capsMore_[MIDEA_FRAME_MAX] = {0};  // the "more" reply the last follow-up answered
  size_t capsMoreLen_ = 0;
  // Why an accepted change was not sent or not taken; "" if there is nothing to report.
  char lastError_[MIDEA_ERROR_MAX] = "";
  // Properties, indexed by PropIx; masks hold propBit(PropIx).
#ifdef MSB_TELEMETRY
  int16_t val_[PI_COUNT] = {-1, -1, -1, -1, -1, -1, -1, -1, -1};   // last value named by the unit, -1 = none
  int16_t want_[PI_COUNT] = {-1, -1, -1, -1, -1, -1, -1, -1, -1};  // waiting to be written, newest wins; -1 = nothing
  uint8_t freshSpeed_ = 0;  // the fresh-air speed last read, also while off
  uint8_t iecoNumber_ = 0;  // the iECO number last read; a write repeats it
#else
  int16_t val_[PI_COUNT] = {-1, -1, -1, -1};   // last value named by the unit, -1 = none
  int16_t want_[PI_COUNT] = {-1, -1, -1, -1};  // waiting to be written, newest wins; -1 = nothing
#endif
  PropMask due_ = PROP_ALL;    // to be read at the next property turn
  PropMask unread_ = PROP_ALL;  // neither answered nor timed out yet (discovery waits)
  uint8_t cleanMisses_ = 0;    // unanswered reads of 0x0039 in a row
  PropMask lag_ = 0;          // written: one contradicting read is ignored
  PropMask wireMask_ = 0;     // what the property frame on the wire is about
  PropMask wireSkipped_ = 0;  // properties the build of that write left out
  bool readBack_ = false;     // a write has ended: the next idle request is its read
  bool statusOwed_ = false;   // the last idle request was a property frame
  uint8_t polls_ = 0;         // status polls since the last property frame
  uint8_t nextRead_ = 0;      // where the routine reads go on: a property, or PI_COUNT + a group
#ifdef MSB_TELEMETRY
  // The group replies, indexed as MIDEA_GROUPS: group_ holds the fields of the groups that are valid.
  MideaGroupData group_ = {};
  bool groupValid_[MIDEA_GROUP_COUNT] = {};
  uint32_t groupMs_[MIDEA_GROUP_COUNT] = {};  // when the group was last answered
  uint8_t groupMiss_[MIDEA_GROUP_COUNT] = {};
  uint8_t wireGroup_ = 0;     // the group query on the wire
#endif
  CleanSend cleanSend_ = CSEND_NONE;
  uint8_t msgId_ = 0;  // FrameData.cpp:15: starts at 0
  Pending pending_ = {-1, NAN, -1, -1, -1, -1, -1, -1, -1};
  KeyMask failed_ = 0;           // failedKeys()
  KeyMask replaced_ = 0;         // replacedKeys()
  KeyMask queuedKeys_ = 0;       // the keys of what pending_ holds
  KeyMask sentKeys_ = 0;         // the keys of the set command on the wire, while sendControl_
  // The oldest command number (numbered()) in pending_, in the set command, among the waiting writes and on the wire.
  uint16_t setQueued_ = 0, setWire_ = 0, propQueued_ = 0, propWire_ = 0;
  bool propAsked_ = false;  // a property write was asked for since numbered(0)
  bool beeper_ = false;          // the beeper setting; kept across begin()
  ClimateState neutral_ = {};
  uint32_t rxFrames_ = 0, txFrames_ = 0, junk_ = 0;
  uint32_t framesAtBegin_ = 0;
};

MideaProtocol instance;

}  // namespace

AcProtocol &mideaProtocol() { return instance; }
uint32_t mideaUnknownFields() { return unknownFields; }
