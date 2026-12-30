// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// tcl_frame.cpp - frame code of the TCL UART protocol (see tcl_frame.h for the sources and their short names).
#include "tcl_frame.h"
#include <string.h>

namespace {

// Status frame, byte offsets from the start byte. PROTO's "payload[n]" is byte n + 5 (PROTO:38).
const size_t ST_MODE = 7;       // PROTO:187-193, TCLAC tclac.h:46-57
const size_t ST_TARGET = 8;     // bits 0..3 set point - 16, bits 4..6 fan step (PROTO:158, TCLAC tclac.cpp:177)
const size_t ST_FUNC = 9;       // PROTO:159
const size_t ST_SWING = 10;     // PROTO:160, TCLAC tclac.h:72-77
const size_t ST_ROOM = 17;      // room temperature (PROTO:203-207)
const size_t ST_ROOM_HALF = 18;
const size_t ST_SLEEP = 19;     // PROTO:163, TCLAC tclac.cpp:265
const size_t ST_QUIET = 33;     // PROTO:167, TCLAC tclac.h:60
const size_t ST_OUTDOOR = 35;   // value - 20 C (PROTO:169)
const size_t ST_VANE_V = 51;    // same coding as set byte 32 (PROTO:178)
const size_t ST_VANE_H = 52;    // same coding as set byte 33 (PROTO:179)

const uint8_t ST_MODE_MASK = 0x0F, ST_POWER = 0x10, ST_DISPLAY = 0x20, ST_ECO = 0x40, ST_TURBO = 0x80;
const uint8_t ST_COMFORT = 0x04, ST_HEALTH = 0x08;
const uint8_t ST_SWING_H = 0x20, ST_SWING_V = 0x40;
const uint8_t ST_SLEEP_BIT = 0x01, ST_QUIET_BIT = 0x80, ST_ROOM_HALF_BIT = 0x08;

// Set frame bits (TCLAC tclac.cpp:338-474, PROTO:96-111).
const uint8_t SET_ECO = 0x80, SET_DISPLAY = 0x40, SET_POWER = 0x04;                  // byte 7
const uint8_t SET_BEEPER = 0x20;  // byte 7: the unit beeps on this frame, on or off (PROTO:100, tclac.cpp:338-341)
const uint8_t SET_QUIET = 0x80, SET_TURBO = 0x40, SET_HEALTH = 0x20, SET_COMFORT = 0x10;  // byte 8
const uint8_t SET_SWING_V = 0x38;  // byte 10, above the fan speed in bits 0..2
const uint8_t SET_SWING_H = 0x08;  // byte 11
const uint8_t SET_SLEEP = 0x01;    // byte 19
// Swing range "full" in a louver byte, the value used when a swing is on and no range is set
// (TCLAC tclac.cpp:512-513, 528; PROTO:132-135).
const uint8_t VANE_FULL = 0x08;

#ifdef MSB_TELEMETRY
// The code flags of a status frame (CODES ac_report.h:33-72): the code of bits 0..7 of the byte at, 0 = no code. A
// unit with no recorded fault has been seen to set 42 and 49 for about 45 s (CAP, 2026-12-15-B-heat-presets.jsonl), so
// a code says nothing about a fault. Codes 81 and 82 are in byte 67, which no accepted length carries. Code 1 has two
// source bits.
struct CodeByte {
  uint8_t at;
  uint8_t code[8];
};
const CodeByte CODE_BYTES[] = {
    {16, {56, 57, 0, 1, 54, 55, 52, 53}},
    {41, {1, 2, 3, 4, 5, 6, 7, 8}},
    {42, {9, 10, 11, 12, 13, 14, 15, 16}},
    {43, {17, 18, 19, 20, 21, 22, 23, 24}},
    {44, {0, 0, 0, 0, 25, 0, 26, 78}},
    {56, {27, 28, 29, 30, 31, 32, 33, 0}},
    {57, {34, 35, 36, 37, 38, 39, 40, 0}},
    {58, {41, 42, 43, 44, 45, 46, 47, 0}},
    {59, {48, 49, 50, 51, 64, 0, 0, 0}},
    {65, {0, 0, 0, 0, 0, 0, 80, 0}},
    {66, {0, 0, 0, 0, 0, 0, 79, 0}},
};
// In bytes 56..59 bit 7 set tells to ignore the byte.
const uint8_t CODE_SUPPRESS_FIRST = 56, CODE_SUPPRESS_LAST = 59, CODE_SUPPRESS = 0x80;

// f is a valid frame: its checksum is at TCL_HEADER + LEN, and no byte from there on is read.
void readCodes(const uint8_t *f, uint8_t *bits) {
  memset(bits, 0, sizeof(UnitCodes::bits));
  const size_t end = TCL_HEADER + f[TCL_OFS_LEN];
  for (const CodeByte &b : CODE_BYTES) {
    if (b.at >= end) continue;
    const uint8_t v = f[b.at];
    if (b.at >= CODE_SUPPRESS_FIRST && b.at <= CODE_SUPPRESS_LAST && (v & CODE_SUPPRESS)) continue;
    for (uint8_t i = 0; i < 8; i++)
      if ((v >> i & 1) && b.code[i]) bits[b.code[i] / 8] |= static_cast<uint8_t>(1u << (b.code[i] % 8));
  }
}
#endif

// Status mode values (TCLAC tclac.h:53-57, PROTO:193, ACH:121).
int8_t modeFromStatus(uint8_t v) {
  switch (v) {
    case 1: return CL_COOL;
    case 2: return CL_FAN;
    case 3: return CL_DRY;
    case 4: return CL_HEAT;
    case 5: return CL_AUTO;
    default: return -1;
  }
}

// Set mode values, which differ from the status ones (TCLAC tclac.cpp:366-383, PROTO:111).
uint8_t modeToSet(int8_t m) {
  switch (m) {
    case CL_HEAT: return 1;
    case CL_DRY: return 2;
    case CL_COOL: return 3;
    case CL_FAN: return 7;
    case CL_AUTO: return 8;
    default: return 0;
  }
}

// Status fan step -> set fan value (PROTO:119-126).
uint8_t fanToSet(uint8_t step) {
  static const uint8_t v[] = {0, 1, 3, 5, 6, 7};
  return step < sizeof(v) ? v[step] : 0;
}

}  // namespace

uint8_t tclXor(const uint8_t *d, size_t n) {
  uint8_t x = 0;
  for (size_t i = 0; i < n; i++) x ^= d[i];
  return x;
}

bool tclFrameValid(const uint8_t *f, size_t n) {
  if (n <= TCL_HEADER || f[0] != TCL_START || f[1] != 0x01 || f[2] != 0x00) return false;
  uint8_t len = f[TCL_OFS_LEN];
  if (len != TCL_LEN_STATUS_61 && len != TCL_LEN_STATUS_65 && len != TCL_LEN_STATUS_68) return false;
  return n == static_cast<size_t>(len) + TCL_HEADER + 1 && tclXor(f, n - 1) == f[n - 1];
}

size_t tclBuildQuery(uint8_t *out) {
  static const uint8_t q[TCL_QUERY_LEN] = {TCL_START, 0x00, 0x01, TCL_CMD_POLL, 0x02, 0x01, 0x00, 0xBD};
  memcpy(out, q, sizeof(q));
  return sizeof(q);
}

size_t tclBuildSet(const TclSettings &s, uint8_t *out) {
  memset(out, 0, TCL_SET_LEN);
  // Header and fixed bytes (TCLAC tclac.cpp:603-618).
  out[0] = TCL_START;
  out[2] = 0x01;
  out[TCL_OFS_CMD] = TCL_CMD_SET;
  out[TCL_OFS_LEN] = TCL_SET_LEN - TCL_HEADER - 1;  // 0x20
  out[5] = 0x03;
  out[6] = 0x01;
  out[13] = 0x01;
  if (s.power) {
    out[7] = SET_POWER | (s.eco ? SET_ECO : 0) | (s.display ? SET_DISPLAY : 0);
    out[8] = modeToSet(s.mode) | (s.quiet ? SET_QUIET : 0) | (s.turbo ? SET_TURBO : 0) |
             (s.health ? SET_HEALTH : 0) | (s.comfort ? SET_COMFORT : 0);
    if (s.sleep) out[19] = SET_SLEEP;
    // Turbo and quiet are sent with the fan speed auto (TCLAC tclac.cpp:398-401, 422-425).
    if (!s.quiet && !s.turbo) out[10] = fanToSet(s.fanStep);
  }
  if (s.beeper) out[7] |= SET_BEEPER;
  // Set point byte: 31 - degrees (TCLAC tclac.cpp:335, 600; ACH:81).
  int t = s.target;
  if (t < TCL_TARGET_MIN) t = TCL_TARGET_MIN;
  if (t > TCL_TARGET_MAX) t = TCL_TARGET_MAX;
  out[9] = static_cast<uint8_t>(TCL_TARGET_MAX - t);
  if (s.swingV) out[10] |= SET_SWING_V;
  if (s.swingH) out[11] = SET_SWING_H;
  out[32] = s.vaneV;
  if (s.swingV && !(s.vaneV & TCL_VANE_V_RANGE)) out[32] |= VANE_FULL;
  out[33] = s.vaneH;
  if (s.swingH && !(s.vaneH & TCL_VANE_H_RANGE)) out[33] |= VANE_FULL;
  out[TCL_SET_LEN - 1] = tclXor(out, TCL_SET_LEN - 1);
  return TCL_SET_LEN;
}

bool tclParseStatus(const uint8_t *f, size_t n, TclSettings &s, float &room, float &outdoor
#ifdef MSB_TELEMETRY
                    , uint8_t *codes
#endif
) {
  if (!tclFrameValid(f, n)) return false;
  if (f[TCL_OFS_CMD] != TCL_CMD_SET && f[TCL_OFS_CMD] != TCL_CMD_POLL) return false;
  s.power = f[ST_MODE] & ST_POWER;
  s.mode = modeFromStatus(f[ST_MODE] & ST_MODE_MASK);
  s.display = f[ST_MODE] & ST_DISPLAY;
  s.eco = f[ST_MODE] & ST_ECO;
  s.turbo = f[ST_MODE] & ST_TURBO;
  s.target = static_cast<int8_t>((f[ST_TARGET] & 0x0F) + TCL_TARGET_MIN);
  s.fanStep = (f[ST_TARGET] >> 4) & 0x07;
  s.comfort = f[ST_FUNC] & ST_COMFORT;
  s.health = f[ST_FUNC] & ST_HEALTH;
  s.swingH = f[ST_SWING] & ST_SWING_H;
  s.swingV = f[ST_SWING] & ST_SWING_V;
  s.sleep = f[ST_SLEEP] & ST_SLEEP_BIT;
  s.quiet = f[ST_QUIET] & ST_QUIET_BIT;
  s.vaneV = f[ST_VANE_V];
  s.vaneH = f[ST_VANE_H];
  s.beeper = false;  // not in a status frame
  // (byte 17 * 2 + bit 3 of byte 18) / 5 - 20 (PROTO:206).
  room = (f[ST_ROOM] * 2 + ((f[ST_ROOM_HALF] & ST_ROOM_HALF_BIT) ? 1 : 0)) / 5.0f - 20.0f;
  outdoor = static_cast<float>(f[ST_OUTDOOR]) - 20.0f;
#ifdef MSB_TELEMETRY
  if (codes) readCodes(f, codes);
#endif
  return true;
}

bool tclDecodeStatus(const TclSettings &s, float room, float outdoor, ClimateState &st) {
  bool modeOk = true;
  if (!s.power) st.mode = CL_OFF;
  else if (s.mode >= 0) st.mode = static_cast<ClMode>(s.mode);
  else modeOk = false;
  if (s.quiet) st.fan = CF_QUIET;
  else if (s.turbo) st.fan = CF_TURBO;
  else {
    switch (s.fanStep) {
      case 0: st.fan = CF_AUTO; break;
      case 1: st.fan = CF_LOW; break;
      case 4:                               // middle, between low and medium in fan speed (PROTO:122-123)
      case 2: st.fan = CF_MEDIUM; break;
      case 5:                               // high
      case 3: st.fan = CF_HIGH; break;      // focus, the fastest step (PROTO:126)
      default: break;
    }
  }
  st.swing = s.swingV ? (s.swingH ? CS_BOTH : CS_VERTICAL) : (s.swingH ? CS_HORIZONTAL : CS_OFF);
  st.target = s.target;
  st.room = room;
  st.outdoor = outdoor;
  st.error = 0;
#ifdef MSB_TELEMETRY
  st.errorKnown = false;  // the status has no error code: its flags are unit codes of unknown meaning (readCodes)
#endif
  st.valid = modeOk;
  return modeOk;
}
