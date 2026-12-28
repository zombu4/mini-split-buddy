// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// proto_aux.cpp - adapter between AcProtocol and the AUX engine in acaux.cpp. The engine does all work on the
// wire; this file only translates between the brand-neutral types and AcState / AcCommand (reference/AUX_SPEC.md).
#include "proto_aux.h"
#include "../acaux.h"
#include "../config.h"
#include <initializer_list>
#include <stdlib.h>
#include <strings.h>

namespace {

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

class AuxProtocol : public AcProtocol {
 public:
  ProtoId id() const override { return PROTO_AUX; }
  const char *name() const override { return "AUX"; }
  // 4800 baud, 8 data bits, even parity, 1 stop bit (AUX_SPEC.md 0).
  LineSettings line() const override { return LineSettings{4800, 8, 'E', 1}; }

  void begin() override {
    framesAtBegin_ = auxStats().rx_frames;
    auxBegin();
  }
  void end() override { auxStop(); }
  void loop() override { auxLoop(); }

  bool linkUp() const override { return auxLinkUp(); }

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
      n.valid = modeOk && fanOk;
      n.swing = mapSwing(s);
      n.target = s.setpoint;
    }
    // Room and outdoor temperature and the error byte come with the big status (AUX_SPEC.md 3.4).
    n.room = s.big_valid ? s.ambient : NAN;
    n.outdoor = s.big_valid ? static_cast<float>(s.t_outdoor) : NAN;
    n.error = s.big_valid ? s.error_byte : 0;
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
  bool startSelfClean(String &err) override {
    const AcState &s = auxState();
    if (!auxLinkUp() || !s.small_valid) { err = F("no status from the unit"); return false; }
    if (s.power) { err = F("self clean only while the unit is off"); return false; }
    AcCommand a;
    a.clean = 1;
    return auxQueueCommand(a, err);
  }
  CleanSend selfCleanOutcome() const override { return auxCleanOutcome(); }

  // 16..32 C in every mode (AUX_SPEC.md 9, aux.h:108-111); the engine checks the same limits.
  void targetRange(ClMode, float &lo, float &hi) const override {
    lo = 16.0f;
    hi = 32.0f;
  }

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
    if (c.swing != -1) {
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
    char buf[256];  // the longest form (all "false", three-digit percent) is under 210 characters
    snprintf_P(buf, sizeof(buf),
             PSTR("{\"turbo\":%s,\"mute\":%s,\"sleep\":%s,\"health\":%s,\"clean\":%s,\"display\":%s,\"mildew\":%s,"
             "\"fahrenheit\":%s,\"power_limit\":%s,\"power_limit_value\":%u,\"vertical_louver\":%u}"),
             jsonBool(s.turbo), jsonBool(s.mute), jsonBool(s.sleep), jsonBool(s.health), jsonBool(s.clean),
             jsonBool(s.display), jsonBool(s.mildew), jsonBool(s.fahrenheit), jsonBool(s.powlim_on),
             static_cast<unsigned>(s.powlim_val), static_cast<unsigned>(s.vlouver));
    out = buf;
  }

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

  size_t probe(uint8_t *out, size_t max) const override { return auxSmallStatusRequest(out, max); }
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

AuxProtocol instance;

}  // namespace

AcProtocol &auxProtocol() { return instance; }
