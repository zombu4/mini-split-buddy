// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// proto_aux.cpp - adapter between AcProtocol and the AUX engine in acaux.cpp. The engine does all work on the
// wire; this file only translates between the brand-neutral types and AcState / AcCommand (reference/AUX_SPEC.md).
#include "proto_aux.h"
#include <new>
#include "../acaux.h"
#include "../config.h"
#ifdef ARDUINO_ARCH_ESP8266
#include "../hal/esp8266/tls_budget.h"
#endif
#include <initializer_list>
#include <stdlib.h>
#include <strings.h>

namespace {

const char NAME[] = "AUX";

// Small-status values -> neutral state. A mode or fan byte outside the values of AUX_SPEC.md 3.3 has no neutral
// equivalent: the state is then reported as not valid.
bool mapMode(const AcState &s, ClMode &mode) {
  if (!s.power) { mode = CL_OFF; return true; }
  switch (s.mode) {
    case MODE_AUTO: mode = CL_AUTO; return true;
    case MODE_COOL: mode = CL_COOL; return true;
    case MODE_DRY: mode = CL_DRY; return true;
    case MODE_HEAT: mode = CL_HEAT; return true;
    case MODE_FAN: mode = CL_FAN; return true;
    default: return false;
  }
}

// Turbo and mute are flags beside the fan speed byte; while one is set it is the fan setting of the unit.
bool mapFan(const AcState &s, ClFan &fan) {
  if (s.turbo) { fan = CF_TURBO; return true; }
  if (s.mute) { fan = CF_QUIET; return true; }
  switch (s.fan) {
    case FAN_AUTO: fan = CF_AUTO; return true;
    case FAN_LOW: fan = CF_LOW; return true;
    case FAN_MEDIUM: fan = CF_MEDIUM; return true;
    case FAN_HIGH: fan = CF_HIGH; return true;
    default: return false;
  }
}

// Vertical swing is v_louver 0, horizontal swing is h_louver 0x00 (AUX_SPEC.md 3.3).
ClSwing mapSwing(const AcState &s) {
  bool v = s.vlouver == 0, h = s.hlouver == 0x00;
  if (v && h) return CS_BOTH;
  if (v) return CS_VERTICAL;
  if (h) return CS_HORIZONTAL;
  return CS_OFF;
}

// "1/on/true/yes" -> 1, "0/off/false/no" -> 0, anything else -> -1.
int parseSwitch(const char *v) {
  if (!strcasecmp(v, "1") || !strcasecmp(v, "on") || !strcasecmp(v, "true") || !strcasecmp(v, "yes")) return 1;
  if (!strcasecmp(v, "0") || !strcasecmp(v, "off") || !strcasecmp(v, "false") || !strcasecmp(v, "no")) return 0;
  return -1;
}

const char *jsonBool(bool b) { return b ? "true" : "false"; }

// RestoreSnap::data of this module: the set state of the small status (AUX_SPEC.md 3.3).
enum SnapAt : uint8_t { SN_MODE, SN_TARGET, SN_FAN, SN_FLAGS, SN_VLOUVER, SN_POWLIM };
const uint8_t SNAP_TURBO = 0x01, SNAP_MUTE = 0x02, SNAP_SLEEP = 0x04, SNAP_HEALTH = 0x08, SNAP_MILDEW = 0x10,
              SNAP_DISPLAY = 0x20, SNAP_FAHRENHEIT = 0x40, SNAP_HSWING = 0x80;
const uint8_t SNAP_NO_POWLIM = 0xFF;  // else the percent, with 0x80 while the limit is on

class AuxProtocol : public AcProtocol {
 public:
  ProtoId id() const override { return PROTO_AUX; }
  const char *name() const override { return NAME; }
  // 4800 baud, 8 data bits, even parity, 1 stop bit (AUX_SPEC.md 0).
  LineSettings line() const override { return LineSettings{4800, 8, 'E', 1}; }

  ~AuxProtocol() override { auxQueueRelease(); }

  void begin() override {
    framesAtBegin_ = auxStats().rx_frames;
    auxBegin();
  }
  void end() override { auxStop(); }
  void loop() override { auxLoop(); }

  bool linkUp() const override { return auxLinkUp(); }
  bool busy() const override { return auxBusy(); }
  void numbered(uint16_t seq) override { auxNumbered(seq); }
  uint16_t unfinished() const override { return auxUnfinished(); }
  KeyMask failedKeys() const override { return auxFailedKeys(); }
  KeyMask replacedKeys() const override { return auxReplacedKeys(); }

  // Built from the engine's state on every call, so it is never older than the last decoded frame.
  const ClimateState &state() const override {
    const AcState &s = auxState();
    ClimateState &n = neutral_;
    n.mode = CL_OFF;
    n.fan = CF_AUTO;
    n.swing = CS_OFF;
    n.target = NAN;
    n.valid = false;
    n.ms = s.small_ms;
    if (s.small_valid) {
      bool modeOk = mapMode(s, n.mode);
      bool fanOk = mapFan(s, n.fan);
      n.valid = modeOk && fanOk && auxStatusFresh();  // an old status does not say what the unit does now
      n.swing = mapSwing(s);
      n.target = s.setpoint;
    }
    // Room and outdoor temperature and the error byte come with the big status (AUX_SPEC.md 3.4).
    const bool big = auxBigFresh(s, millis(), cfg.poll_ms);  // an old one is not served as current
    n.errorKnown = big;
    n.room = big ? s.ambient : NAN;
    n.outdoor = big ? static_cast<float>(s.t_outdoor) : NAN;
    n.error = big ? s.error_byte : 0;
    return neutral_;
  }

  // Modes, louvers, half degrees, turbo and mute: AUX_SPEC.md 3.3; outdoor temperature: 3.4.
  // Self clean is the clean bit of the set frame (AUX_SPEC.md 3.3, body byte 18 bit 0x04); a disabled engine sends
  // nothing, so it cannot start one.
  uint32_t caps() const override {
    const uint32_t c = CAP_HEAT | CAP_DRY | CAP_FAN_ONLY | CAP_SWING_V | CAP_SWING_H | CAP_HALF_DEG | CAP_OUTDOOR |
                       CAP_TURBO | CAP_QUIET;
    return cfg.aux_enabled ? c | CAP_SELF_CLEAN : c;
  }

  // Only with the unit off (AUX_SPEC.md 4.4, CLEAN row: allowed only when power is off); the engine checks that
  // again when it builds the set frame.
  int8_t selfCleanRunning() const override {
    const AcState &s = auxState();
    if (!auxLinkUp() || !s.small_valid || !auxStatusFresh()) return -1;
    return s.clean && !s.power ? 1 : 0;  // the clean bit with power off (AUX_SPEC.md 3.3)
  }
  bool restoreSupported() const override { return auxRestoreEnabled; }
  bool cleanNeedsOff() const override { return true; }
  // The Della unit's clean took 63.1 to 63.9 minutes (measured on a Della unit, 2026-12-28): an end before 60 minutes
  // means it was stopped, and none by 95 minutes is given up.
  void cleanDuration(uint32_t &minS, uint32_t &maxS) const override {
    minS = 60 * 60;
    maxS = 95 * 60;
  }
  // Minutes since the last IR command, body byte 4 bits 0-5 (AUX_SPEC.md 3.3; auxproto.md:905: commands of a dongle
  // do not reset it).
  int16_t remoteMinutes() const override {
    const AcState &s = auxState();
    return s.small_valid && auxStatusFresh() ? static_cast<int16_t>(s.small_body[4] & 0x3F) : -1;
  }

  bool restoreSnapshot(RestoreSnap &out) const override {
    const AcState &s = auxState();
    ClMode mode = CL_OFF;
    if (!auxLinkUp() || !auxStatusFresh() || !s.power || !mapMode(s, mode)) return false;
    out = RestoreSnap{};
    out.proto = PROTO_AUX;
    out.mode = static_cast<int8_t>(mode);
    out.data[SN_MODE] = s.mode;
    out.data[SN_TARGET] = static_cast<uint8_t>(lroundf(s.setpoint * 2.0f));
    out.data[SN_FAN] = s.fan;
    out.data[SN_FLAGS] = static_cast<uint8_t>((s.turbo ? SNAP_TURBO : 0) | (s.mute ? SNAP_MUTE : 0) |
                                              (s.sleep ? SNAP_SLEEP : 0) | (s.health ? SNAP_HEALTH : 0) |
                                              (s.mildew ? SNAP_MILDEW : 0) | (s.display ? SNAP_DISPLAY : 0) |
                                              (s.fahrenheit ? SNAP_FAHRENHEIT : 0) |
                                              (s.hlouver == 0x00 ? SNAP_HSWING : 0));
    out.data[SN_VLOUVER] = s.vlouver;
    out.data[SN_POWLIM] = s.big_valid && s.inverter
                              ? static_cast<uint8_t>((s.powlim_val & 0x7F) | (s.powlim_on ? 0x80 : 0))
                              : SNAP_NO_POWLIM;
    return true;
  }

  // One set command with every setting, under the engine's own rules (auxQueueCommand).
  bool restoreApply(const RestoreSnap &snap, String &err) override {
    if (snap.proto != PROTO_AUX) { err = F("bad snapshot"); return false; }
    const uint8_t f = snap.data[SN_FLAGS];
    AcCommand a;
    a.power = 1;
    a.mode = snap.data[SN_MODE];
    const float target = snap.data[SN_TARGET] / 2.0f;
    bool ownTarget = snap.data[SN_MODE] != MODE_FAN;  // a mode that takes a set temperature
    // Where none is sent in auto, the whole command would be refused with one.
    ownTarget = ownTarget && !(snap.data[SN_MODE] == MODE_AUTO && auxAutoOwn(cfg));
    if (ownTarget && target >= 16 && target <= 32) a.setpoint = target;
    // Every setting is set, whatever the status says after the clean (the Della unit reads mildew off then,
    // measured on a Della unit, 2026-12-28). A fan speed clears turbo and mute; the engine applies them after it.
    const uint8_t fan = snap.data[SN_FAN];
    if (fan == FAN_AUTO || fan == FAN_LOW || fan == FAN_MEDIUM || fan == FAN_HIGH) a.fan = fan;
    a.turbo = (f & SNAP_TURBO) ? 1 : 0;
    a.mute = (f & SNAP_MUTE) ? 1 : 0;
    a.sleep = (f & SNAP_SLEEP) ? 1 : 0;
    a.health = (f & SNAP_HEALTH) ? 1 : 0;
    a.mildew = (f & SNAP_MILDEW) ? 1 : 0;
    a.display = (f & SNAP_DISPLAY) ? 1 : 0;
    a.fahrenheit = (f & SNAP_FAHRENHEIT) ? 1 : 0;
    a.hswing = (f & SNAP_HSWING) ? 1 : 0;
    if (snap.data[SN_VLOUVER] <= 7 && snap.data[SN_VLOUVER] != 6) a.vlouver = snap.data[SN_VLOUVER];
    const uint8_t limit = snap.data[SN_POWLIM];
    // The engine refuses the whole command for a power limit before a big status says inverter (after a restart).
    const AcState &now = auxState();
    if (now.big_valid && now.inverter && limit != SNAP_NO_POWLIM && (limit & 0x7F) >= 30 && (limit & 0x7F) <= 100) {
      a.powlim_on = (limit & 0x80) ? 1 : 0;
      a.powlim_val = limit & 0x7F;
    }
    return auxQueueCommand(a, err);
  }

  bool startSelfClean(String &err) override {
    const AcState &s = auxState();
    if (!auxLinkUp() || !s.small_valid || !auxStatusFresh()) { err = F("no status from the unit"); return false; }
    if (s.power) { err = F("self clean only while the unit is off"); return false; }
    AcCommand a;
    a.clean = 1;
    a.scheduled = true;
    return auxQueueCommand(a, err);
  }
  CleanSend selfCleanOutcome() const override { return auxCleanOutcome(); }

  // 16..32 C in every mode (AUX_SPEC.md 9, aux.h:108-111); the engine checks the same limits.
  void targetRange(ClMode, float &lo, float &hi) const override {
    lo = 16.0f;
    hi = 32.0f;
  }

  // One AUX unit (a Della, measured 2026-12-29) acknowledged set temperatures in auto and held 25 C. No status field
  // read here tells whether a unit would take one, so the setting "Unit holds its own temperature in AUTO" decides for
  // every AUX unit; it is on unless switched off.
  bool targetFixed(ClMode m) const override { return m == CL_AUTO && auxAutoOwn(cfg); }

  // The set frame has its own power bit (AUX_SPEC.md 3.3, body byte 10), and the engine takes power without a mode.
  bool powerDirect() const override { return true; }

  bool apply(const ClimateCommand &c, String &err) override {
    AcCommand a;
    if (c.power == 1) a.power = 1;
    switch (c.mode) {
      case -1: break;
      case CL_OFF: a.power = 0; break;
      case CL_AUTO: a.mode = MODE_AUTO; break;  // the engine switches the unit on with a chosen mode
      case CL_COOL: a.mode = MODE_COOL; break;
      case CL_DRY: a.mode = MODE_DRY; break;
      case CL_HEAT: a.mode = MODE_HEAT; break;
      case CL_FAN: a.mode = MODE_FAN; break;
      default: err = F("bad mode"); return false;
    }
    a.setpoint = c.target;  // NAN leaves it; the engine checks the 16..32 range
    switch (c.fan) {
      case -1: break;
      case CF_AUTO: a.fan = FAN_AUTO; break;
      case CF_LOW: a.fan = FAN_LOW; break;
      case CF_MEDIUM: a.fan = FAN_MEDIUM; break;
      case CF_HIGH: a.fan = FAN_HIGH; break;
      case CF_TURBO: a.turbo = 1; break;
      case CF_QUIET: a.mute = 1; break;
      default: err = F("bad fan"); return false;
    }
    a.byFan = c.fan == CF_TURBO ? AK_TURBO : c.fan == CF_QUIET ? AK_MUTE : 0;
    if (c.swing != -1) {
      a.bySwing = true;
      // AUX_SPEC.md 4.4 (swing rows): a fixed vertical position is kept when vertical swing is not wanted,
      // and 7 (stop) is sent if it was swinging.
      const AcState &s = auxPendingState();
      int8_t keepV = (s.small_valid && s.vlouver != 0) ? s.vlouver : 7;
      switch (c.swing) {
        case CS_OFF: a.hswing = 0; a.vlouver = keepV; break;
        case CS_VERTICAL: a.hswing = 0; a.vlouver = 0; break;
        case CS_HORIZONTAL: a.hswing = 1; a.vlouver = keepV; break;
        case CS_BOTH: a.hswing = 1; a.vlouver = 0; break;
        default: err = F("bad swing"); return false;
      }
    }
    return auxQueueCommand(a, err);
  }

  // AUX-only settings from the small status; "{}" until the unit has reported it.
  void extrasJson(String &out) const override {
    const AcState &s = auxState();
    if (!s.small_valid) { out = "{}"; return; }
    // "indoor_fan": the indoor fan's real speed of the big status (0 off .. 7), only while that status is current;
    // otherwise the key is left out. A reading (extraReadOnly()).
    char fan[20] = "";
    if (auxBigFresh(s, millis(), cfg.poll_ms))
      snprintf_P(fan, sizeof(fan), PSTR(",\"indoor_fan\":%u"), static_cast<unsigned>(s.real_fan));
    char buf[256];  // the longest form (all "false", three-digit percent, indoor_fan) is 200 characters
    snprintf_P(buf, sizeof(buf),
             PSTR("{\"turbo\":%s,\"mute\":%s,\"sleep\":%s,\"health\":%s,\"clean\":%s,\"display\":%s,\"mildew\":%s,"
             "\"fahrenheit\":%s,\"power_limit\":%s,\"power_limit_value\":%u,\"vertical_louver\":%u%s}"),
             jsonBool(s.turbo), jsonBool(s.mute), jsonBool(s.sleep), jsonBool(s.health), jsonBool(s.clean),
             jsonBool(s.display), jsonBool(s.mildew), jsonBool(s.fahrenheit), jsonBool(s.powlim_on),
             static_cast<unsigned>(s.powlim_val), static_cast<unsigned>(s.vlouver), fan);
    out = buf;
  }

  bool extraReadOnly(const char *key) const override { return !strcmp_P(key, PSTR("indoor_fan")); }

  bool extraInfo(const char *key, ExtraInfo &out) const override {
    // The louver values auxQueueCommand() takes (acaux.cpp: 0..7 without 6); names as AcState::vlouver (acaux.h).
    // In flash (PROGMEM), texts and lists.
    static const char N0[] PROGMEM = "0", N1[] PROGMEM = "1", N2[] PROGMEM = "2", N3[] PROGMEM = "3",
                      N4[] PROGMEM = "4", N5[] PROGMEM = "5", N7[] PROGMEM = "7";
    static const char SWING[] PROGMEM = "swing", TOP[] PROGMEM = "top", UPPER[] PROGMEM = "upper middle",
                      MIDDLE[] PROGMEM = "middle", LOWER[] PROGMEM = "lower middle", BOTTOM[] PROGMEM = "bottom",
                      STOP[] PROGMEM = "stop";
    static const char *const LOUVER[] PROGMEM = {N0, N1, N2, N3, N4, N5, N7, nullptr};
    static const char *const LOUVER_NAMES[] PROGMEM = {SWING, TOP, UPPER, MIDDLE, LOWER, BOTTOM, STOP, nullptr};
    const AcState &s = auxState();
    // The engine takes the two power limit keys only after a big status that says inverter (auxQueueCommand).
    const bool inverter = s.big_valid && s.inverter;
    for (const char *k : {"turbo", "mute", "sleep", "health", "clean", "display", "mildew", "fahrenheit"}) {
      if (!strcmp(key, k)) { extraSwitch(out); return true; }
    }
    if (!strcmp(key, "power_limit")) { extraSwitch(out, inverter); return true; }
    if (!strcmp(key, "power_limit_value")) {
      out = ExtraInfo{EX_NUMBER, 30, 100, 1, nullptr, nullptr, "%", inverter};  // the range of applyExtra()
      return true;
    }
    if (!strcmp(key, "vertical_louver")) {
      out = ExtraInfo{EX_CHOICE, 0, 0, 0, LOUVER, LOUVER_NAMES, "", s.small_valid};
      return true;
    }
    return false;
  }

  bool applyExtra(const String &key, const String &val, String &err) override {
    AcCommand a;
    const char *k = key.c_str();
    const char *v = val.c_str();
    if (!strcmp(k, "vertical_louver")) {
      // One digit; the engine refuses 6 and values above 7.
      if (v[0] < '0' || v[0] > '9' || v[1]) { err = F("bad vertical_louver (0..5, 7)"); return false; }
      a.vlouver = v[0] - '0';
      return auxQueueCommand(a, err);
    }
    if (!strcmp(k, "power_limit_value")) {
      // Percent, a whole number; the engine refuses it on a unit that is not an inverter.
      char *end = nullptr;
      const long n = strtol(v, &end, 10);
      if (end == v || *end || n < 30 || n > 100) { err = F("bad power_limit_value (30..100)"); return false; }
      a.powlim_val = static_cast<int16_t>(n);
      return auxQueueCommand(a, err);
    }
    int8_t *field = nullptr;
    if (!strcmp(k, "turbo")) field = &a.turbo;
    else if (!strcmp(k, "mute")) field = &a.mute;
    else if (!strcmp(k, "sleep")) field = &a.sleep;
    else if (!strcmp(k, "health")) field = &a.health;
    else if (!strcmp(k, "clean")) field = &a.clean;
    else if (!strcmp(k, "display")) field = &a.display;
    else if (!strcmp(k, "mildew")) field = &a.mildew;
    else if (!strcmp(k, "fahrenheit")) field = &a.fahrenheit;
    else if (!strcmp(k, "power_limit")) field = &a.powlim_on;
    if (!field) { err = F("unknown key"); return false; }
    int b = parseSwitch(v);
    if (b < 0) { err = F("bad value"); return false; }
    *field = b;
    return auxQueueCommand(a, err);
  }

  size_t probe(uint8_t *out, size_t max) const override { return auxProbeRequest(out, max); }
  // The engine counts a received frame only after its CRC matched.
  bool frameSeen() const override { return auxStats().rx_frames != framesAtBegin_; }
  void setListenOnly(bool on) override { auxSetListenOnly(on); }
  void setPaused(bool on) override { auxSetPaused(on); }
  uint32_t trafficCount() const override {
    const AcStats &t = auxStats();
    return t.rx_frames + t.tx_frames + t.rx_junk_bytes;
  }

 private:
  uint32_t framesAtBegin_ = 0;
  mutable ClimateState neutral_ = {};
};

// The command queue exists with the module (acaux.h).
AcProtocol *create() {
  if (!auxQueueBegin()) return nullptr;
  AuxProtocol *p = new (std::nothrow) AuxProtocol;
  if (!p) auxQueueRelease();
  return p;
}

// The heap model counts the running module's two blocks: the module and its command queue (tls_budget.h).
#ifdef ARDUINO_ARCH_ESP8266
static_assert(sizeof(AuxProtocol) + 8 + AUX_QUEUE_MAX * sizeof(AcCommand) + 8 <= tlsbudget::MODULE_HEAP,
              "tls_budget.h counts a smaller protocol module");
#endif

}  // namespace

// On since the logged clean of the Della unit (measured on a Della unit, 2026-12-28).
bool auxRestoreEnabled = true;

const ProtoModule auxModule = {PROTO_AUX, NAME, create};
