// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// protocol.h - what every AC protocol module provides, and the brand-neutral climate state and command
// that the rest of the firmware works with. No wire format appears here.
#pragma once
#include <Arduino.h>
#include <cmath>

// Protocol identifiers. The values are stored in Config::protocol, so they never change.
enum ProtoId : uint8_t { PROTO_NONE = 0, PROTO_AUX = 1, PROTO_MIDEA = 2, PROTO_HAIER = 3, PROTO_TCL = 4 };

// Operating mode, fan speed and swing of a unit, independent of the protocol's own byte values.
enum ClMode : uint8_t { CL_OFF, CL_AUTO, CL_COOL, CL_DRY, CL_HEAT, CL_FAN };
enum ClFan : uint8_t { CF_AUTO, CF_LOW, CF_MEDIUM, CF_HIGH, CF_TURBO, CF_QUIET };
enum ClSwing : uint8_t { CS_OFF, CS_VERTICAL, CS_HORIZONTAL, CS_BOTH };

// Last known state of the indoor unit. Temperatures are degrees C; NAN means the unit does not report it.
struct ClimateState {
  bool valid;       // false until the unit has reported its state
  uint32_t ms;      // millis() of the last report
  ClMode mode;
  float target;     // set temperature
  ClFan fan;
  ClSwing swing;
  float room;       // indoor temperature
  float outdoor;    // outdoor temperature
  uint8_t error;    // the unit's error code, 0 = none; says something only while errorKnown
#ifdef MSB_TELEMETRY
  bool errorKnown;  // the module has read error from the unit's own status; false: reported as null, never as 0
#endif
};

#ifdef MSB_TELEMETRY  // the 4 MB and RTL8720CF builds (platformio.ini); the regular 1 MB build has no room for this
// Readings of the unit beyond its neutral state, for the web page and GET /api/state only (midea-props-design.md,
// Addendum 22 critique B4). NAN and -1 mean there is no reading, and the key is then left out.
struct UnitReadings {
  float coilIndoor = NAN, coilOutdoor = NAN, discharge = NAN;  // degrees C
  int16_t compressorHz = -1, compressorTargetHz = -1, compressorAmps = -1, supplyVolts = -1;
  int32_t outdoorFanRpm = -1, outdoorPowerW = -1;
  int32_t indoorFanTargetRpm = -1, indoorFanRpm = -1;
  int16_t humidity = -1, targetHumidity = -1;  // percent
  int8_t defrost = -1, filterAlert = -1, display = -1, followMe = -1;  // 0 / 1
};

// Code numbers a unit sends whose meaning is not known (TCL) or not confirmed (Haier smartAir2). They are no error
// code: they never go into ClimateState::error. Bit n % 8 of bits[n / 8] is code n, codes 0..87.
struct UnitCodes {
  bool known;  // codes have been read on this link; false: reported as null
  uint8_t bits[11];
};
#endif

// A change request. A field at its default is left as it is.
struct ClimateCommand {
  int8_t mode = -1;    // ClMode
  float target = NAN;  // degrees C
  int8_t fan = -1;     // ClFan
  int8_t swing = -1;   // ClSwing
  int8_t power = -1;   // 1 = switch on in the mode the unit holds; only for a module with powerDirect()
};

// A set point rounded to the step a module takes: 0.5 degree (half) or 1 degree. NAN stays NAN. A home automation
// system set to Fahrenheit sends the converted value (72 F is 22.22 C), see
// openhab-critique.md B3.
inline float setPointStep(float t, bool half) { return half ? std::round(t * 2.0f) / 2.0f : std::round(t); }

// The setting names of the API's commands, as bits of AcProtocol::failedKeys() (midea-props-design.md, Addendum 17
// critique B3 and S3). The order is that of the names in api_core.cpp. A power command of a module without a power
// extra is the mode. The keys of the further Midea controls are the last ones and exist only under MSB_TELEMETRY, where
// the masks have 64 bits.
enum ApiKey : uint8_t {
  AK_TARGET, AK_MODE, AK_FAN, AK_SWING, AK_POWER, AK_TURBO, AK_MUTE, AK_SLEEP, AK_HEALTH, AK_CLEAN, AK_DISPLAY,
  AK_MILDEW, AK_FAHRENHEIT, AK_POWER_LIMIT, AK_POWER_LIMIT_VALUE, AK_VERTICAL_LOUVER, AK_HORIZONTAL_LOUVER, AK_ECO,
  AK_COMFORT, AK_BEEPER, AK_VERTICAL_SWING_RANGE, AK_HORIZONTAL_SWING_RANGE, AK_FAN_STEP, AK_QUIET, AK_HEAT_10C,
  AK_LOCK_REMOTE, AK_BREEZE_AWAY, AK_IONIZER, AK_FREEZE_PROTECTION, AK_SWING_ANGLE_V, AK_SWING_ANGLE_H,
#ifdef MSB_TELEMETRY
  AK_FRESH_AIR, AK_JET_COOL, AK_OUTDOOR_SILENT, AK_IECO, AK_GEAR,
#endif
  AK_COUNT
};
// A set of keys, one bit per ApiKey.
#ifdef MSB_TELEMETRY
using KeyMask = uint64_t;
static_assert(AK_COUNT <= 64, "a KeyMask has 64 bits");
#else
using KeyMask = uint32_t;
static_assert(AK_COUNT <= 32, "a KeyMask has 32 bits");
#endif
// The AUX, Haier and TCL modules keep their masks in 32 bits: none of their keys may lie above bit 31.
static_assert(AK_SWING_ANGLE_H < 32, "the keys of AUX, Haier and TCL fit 32 bits");
constexpr KeyMask keyBit(ApiKey k) { return static_cast<KeyMask>(1) << k; }
// The keys a neutral command names.
inline KeyMask commandKeys(const ClimateCommand &c) {
  return (std::isnan(c.target) ? 0 : keyBit(AK_TARGET)) | (c.mode != -1 ? keyBit(AK_MODE) : 0) |
         (c.fan != -1 ? keyBit(AK_FAN) : 0) | (c.swing != -1 ? keyBit(AK_SWING) : 0) |
         (c.power != -1 ? keyBit(AK_POWER) : 0);
}

// The older of two command numbers (16 bit, wrapping, api_core.h CommandSeq); 0 stands for none.
inline uint16_t olderSeq(uint16_t a, uint16_t b) {
  if (!a) return b;
  if (!b) return a;
  return static_cast<int16_t>(b - a) < 0 ? b : a;
}

// What a unit was set to before a self clean that switches it off. The module that took it owns the meaning of data;
// mode is the neutral mode, by which the restore is checked. Kept in RTC user memory, so it is plain bytes.
struct RestoreSnap {
  uint8_t proto;  // ProtoId
  int8_t mode;    // ClMode, never CL_OFF
  uint8_t data[18];
};

// Capability bits returned by AcProtocol::caps().
static const uint32_t CAP_HEAT = 1u << 0;      // has heat mode
static const uint32_t CAP_DRY = 1u << 1;       // has dry mode
static const uint32_t CAP_FAN_ONLY = 1u << 2;  // has fan-only mode
static const uint32_t CAP_SWING_V = 1u << 3;   // vertical swing
static const uint32_t CAP_SWING_H = 1u << 4;   // horizontal swing
static const uint32_t CAP_HALF_DEG = 1u << 5;  // set temperature in 0.5 degree steps
static const uint32_t CAP_OUTDOOR = 1u << 6;   // reports the outdoor temperature
static const uint32_t CAP_TURBO = 1u << 7;     // turbo fan
static const uint32_t CAP_QUIET = 1u << 8;     // quiet fan
static const uint32_t CAP_SELF_CLEAN = 1u << 9;  // the module can start a self clean (startSelfClean)

// UART line settings of a protocol.
struct LineSettings {
  uint32_t baud;
  uint8_t data_bits;  // 5..8
  uint8_t parity;     // the character 'N' (none), 'E' (even) or 'O' (odd)
  uint8_t stop_bits;  // 1 or 2
};

// Description of one writable key of extrasJson(), from which the web page, the API and Home Assistant build the
// control for it. It states what applyExtra() accepts. The texts it points to may be in flash (PROGMEM): read them
// with the _P calls, which take RAM addresses too.
enum ExtraKind : uint8_t { EX_BOOL, EX_NUMBER, EX_CHOICE };
struct ExtraInfo {
  ExtraKind kind;
  int min, max, step;          // EX_NUMBER: the whole numbers accepted
  const char *const *options;  // EX_CHOICE: the values accepted, in order, ending with nullptr
  const char *const *labels;   // EX_CHOICE: a name for each option, same order and end
  const char *unit;            // "" for none
  bool available;              // false: this unit does not have the setting, so no control is shown
  const char *help;            // a note for the person who sets it, nullptr for none
};
// An on / off setting.
inline void extraSwitch(ExtraInfo &out, bool available = true) {
  out = ExtraInfo{EX_BOOL, 0, 0, 0, nullptr, nullptr, "", available, nullptr};
}

// What became of the self clean that startSelfClean() queued. SENT means the frame that asks for it was written to the
// UART. AUX and Haier get no confirmation of the clean. Midea answers the frame: it stays PENDING until that answer,
// and is SENT when the unit takes it or does not answer. REFUSED: the unit answered that it does not take it. Every
// other value after SENT says why the frame never went out.
enum CleanSend : uint8_t {
  CSEND_NONE = 0,  // nothing was queued since the module started
  CSEND_PENDING,   // queued, not on the wire yet
  CSEND_SENT,
  CSEND_RUNNING,   // the unit was on, or cleaning, when the frame was due
  CSEND_NO_LINK,   // the link or the module stopped
  CSEND_SILENCED,  // listen only or TCP bridge
  CSEND_NO_REPLY,  // the unit did not answer the request that goes before the frame
  CSEND_REPLACED,  // a newer command took its place
  CSEND_REFUSED,   // the frame went out and the unit refused it
};

// One protocol module. The registry opens the UART with line(), then calls begin(); loop() runs on every
// main loop pass until end() is called.
class AcProtocol {
 public:
  virtual ProtoId id() const = 0;
  virtual const char *name() const = 0;
  virtual LineSettings line() const = 0;

  virtual void begin() = 0;  // start the link driver; the UART is already open
  virtual void end() = 0;    // stop using the UART
  virtual void loop() = 0;   // read, parse, send

  virtual bool linkUp() const = 0;                // the unit is answering
  // True while an accepted command is queued or its exchange with the unit has not ended (answered, given up or
  // dropped).
  virtual bool busy() const = 0;
  // The command just applied has the number seq (api_core.h CommandSeq): what it left queued finishes with it.
  // numbered(0) comes before a command that will get a number is applied.
  virtual void numbered(uint16_t seq) = 0;
  // The oldest number whose command is queued or on the wire, 0 = none. The API's "cmd_seq" stays below it, so that it
  // advances frame by frame under an unbroken stream of commands.
  virtual uint16_t unfinished() const = 0;
  // keyBit()s of the settings that were accepted and then not sent, refused or left unanswered. A bit is cleared when
  // a newer command for that setting is accepted, and all of them by begin().
  virtual KeyMask failedKeys() const = 0;
  // Those of failedKeys() that a later command turned off or overwrote while they waited (state "replaced_keys").
  virtual KeyMask replacedKeys() const { return 0; }
  virtual const ClimateState &state() const = 0;
#ifdef MSB_TELEMETRY
  // Writes the readings the module has now into out, which starts with none; the others are left as they are.
  virtual void readings(UnitReadings &out) const { (void)out; }
#endif
  virtual uint32_t caps() const = 0;              // CAP_* bits
  // The set points apply() accepts in mode m, degrees C. CL_OFF asks for the limits that hold without a mode.
  virtual void targetRange(ClMode m, float &lo, float &hi) const = 0;
#ifdef MSB_TELEMETRY
  // True for a mode in which the dongle sends no set temperature: apply() refuses one, and the
  // capabilities list the mode in "target"."fixed_modes". A module may answer by a setting (AUX in auto,
  // auxAutoOwn()), so it is asked each time.
  virtual bool targetFixed(ClMode m) const { (void)m; return false; }
  // False: the protocol has no unit codes, and out is left as it was.
  virtual bool unitCodes(UnitCodes &out) const { (void)out; return false; }
#endif
  // True for a key of extrasJson() that is a reading: applyExtra() does not take it.
  virtual bool extraReadOnly(const char *key) const { (void)key; return false; }
  // Describes a writable key of extrasJson(); false for a reading and for a key the module does not know.
  virtual bool extraInfo(const char *key, ExtraInfo &out) const { (void)key; (void)out; return false; }
  // False while the module is still finding out what the unit has; MQTT discovery waits, so that no entity is removed
  // only because it is not known yet.
  virtual bool discoveryReady() const { return true; }
  // True if apply() takes ClimateCommand::power,so that "power on" needs no mode.
  virtual bool powerDirect() const { return false; }
  // The ClMode other than CL_OFF that the last status carries also while the unit is off; -1 if it carries none.
  virtual int8_t storedMode() const { return -1; }
  // Queue a change; false with a reason in err if it cannot be done.
  virtual bool apply(const ClimateCommand &c, String &err) = 0;
  // Settings only this protocol has: written into out as JSON, and changed by key and value. out is "{}" until the
  // unit has reported its status, and has at least one key after that (discovery waits for it).
  virtual void extrasJson(String &out) const = 0;
  virtual bool applyExtra(const String &key, const String &val, String &err) = 0;
  // Queue the start of a self clean; false with a reason in err. Only a module with CAP_SELF_CLEAN can do it.
  virtual bool startSelfClean(String &err) {
    err = F("not supported");
    return false;
  }
  // What became of the start queued last; the scheduler asks until it is no longer CSEND_PENDING.
  virtual CleanSend selfCleanOutcome() const { return CSEND_NONE; }
  // Whether the unit reports a self clean running: 1 yes, 0 no, -1 not known (no link, no reading).
  virtual int8_t selfCleanRunning() const { return -1; }

  // Restoring after a weekly self clean of a unit that was on (cleansched.h). False: the scheduler leaves a running
  // unit alone.
  virtual bool restoreSupported() const { return false; }
  // True if the unit takes a self clean only while off: the scheduler switches it off first.
  virtual bool cleanNeedsOff() const { return false; }
  // A self clean that ends sooner than minS was interrupted; one with no end by maxS is given up.
  virtual void cleanDuration(uint32_t &minS, uint32_t &maxS) const { minS = 20 * 60; maxS = 60 * 60; }
  // Minutes since the last command of the unit's own remote (0..59, wraps), -1 if the unit does not report it.
  virtual int16_t remoteMinutes() const { return -1; }
  // What the unit is set to now; false if it is off or its state is not known.
  virtual bool restoreSnapshot(RestoreSnap &out) const { (void)out; return false; }
  // Queue the commands that set the unit to s again; false with a reason in err.
  virtual bool restoreApply(const RestoreSnap &s, String &err) {
    (void)s;
    err = F("not supported");
    return false;
  }

  // Detection support.
  virtual size_t probe(uint8_t *out, size_t max) const = 0;  // read-only query frame; returns its length
  virtual bool frameSeen() const = 0;        // a valid frame of this protocol has arrived since begin()
  // Valid frames since begin() that count towards a detection match; a module with a weak frame check counts more
  // strictly than frameSeen() and the detector asks it for more than one.
  virtual uint32_t matchCount() const { return frameSeen() ? 1 : 0; }
  // The detector has written this module's probe() frame to the line. A module whose frame check accepts its own
  // frames remembers it, so that an echo (TX looped back to RX) does not count as the unit.
  virtual void probeSent(const uint8_t *f, size_t n) { (void)f; (void)n; }
  virtual void setListenOnly(bool on) = 0;   // parse only, transmit nothing (protocol detection)
  // Transmit nothing while a TCP bridge client owns the line; independent of setListenOnly().
  virtual void setPaused(bool on) = 0;
  virtual uint32_t trafficCount() const = 0; // grows with traffic on the line (drives the activity LED)
};
