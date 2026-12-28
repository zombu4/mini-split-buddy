// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// protocol.h - what every AC protocol module provides, and the brand-neutral climate state and command
// that the rest of the firmware works with. No wire format appears here.
#pragma once
#include <Arduino.h>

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
  uint8_t error;    // the unit's error code, 0 = none
};

// A change request. A field at its default is left as it is.
struct ClimateCommand {
  int8_t mode = -1;    // ClMode
  float target = NAN;  // degrees C
  int8_t fan = -1;     // ClFan
  int8_t swing = -1;   // ClSwing
  int8_t power = -1;   // 1 = switch on in the mode the unit holds; only for a module with powerDirect()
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
// UART; the unit does not confirm the clean. Every value after SENT says why the frame never went out.
enum CleanSend : uint8_t {
  CSEND_NONE = 0,  // nothing was queued since the module started
  CSEND_PENDING,   // queued, not on the wire yet
  CSEND_SENT,
  CSEND_RUNNING,   // the unit was on, or cleaning, when the frame was due
  CSEND_NO_LINK,   // the link or the module stopped
  CSEND_SILENCED,  // listen only or TCP bridge
  CSEND_NO_REPLY,  // the unit did not answer the request that goes before the frame
  CSEND_REPLACED,  // a newer command took its place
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
  virtual const ClimateState &state() const = 0;
  virtual uint32_t caps() const = 0;              // CAP_* bits
  // The set points apply() accepts in mode m, degrees C. CL_OFF asks for the limits that hold without a mode.
  virtual void targetRange(ClMode m, float &lo, float &hi) const = 0;
  // True for a key of extrasJson() that is a reading: applyExtra() does not take it.
  virtual bool extraReadOnly(const char *key) const { (void)key; return false; }
  // Describes a writable key of extrasJson(); false for a reading and for a key the module does not know.
  virtual bool extraInfo(const char *key, ExtraInfo &out) const { (void)key; (void)out; return false; }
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
