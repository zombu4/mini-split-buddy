// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// haier_frame.cpp - Haier UART frames: build, check, receive, decode status, write control data. Sources HP and ESPH
// are named in haier_frame.h.
#include "haier_frame.h"
#include <cmath>
#include <string.h>

namespace {

// smartAir2 control bytes, counted from the first one (ESPH smartair2_packet.h:9-77; the comment "// 10" there is
// index 0). Bit fields are allocated from the lowest bit up.
const size_t SA_ROOM = 1;      // room temperature, 1 C steps (:14)
const size_t SA_CNTRL = 5;     // 0x7F from the unit, 0x00 from the dongle (:22)
const size_t SA_MODE = 11;     // (:34)
const size_t SA_FAN = 13;      // (:38)
const size_t SA_SWING = 15;    // 1 = both directions (:42-44)
const size_t SA_FLAGS = 17;    // (:51-56)
const size_t SA_FLAGS2 = 19;   // (:61-67)
const size_t SA_TARGET = 23;   // set point - 16 (:76)
const uint8_t SA_POWER = 0x01, SA_HEALTH = 0x08, SA_HALF = 0x20, SA_TEN = 0x40;                        // SA_FLAGS
const uint8_t SA_USE_SWING = 0x01, SA_TURBO = 0x02, SA_QUIET = 0x04, SA_SWING_H = 0x08, SA_SWING_V = 0x10;  // FLAGS2
const uint8_t SA_DISPLAY_OFF = 0x20;  // FLAGS2: set = display off (smartair2_packet.h:67, smartair2_climate.cpp:382)
// Mode and fan values (ESPH smartair2_packet.h:5-7).
const uint8_t SA_M_AUTO = 0, SA_M_COOL = 1, SA_M_HEAT = 2, SA_M_FAN = 3, SA_M_DRY = 4;
const uint8_t SA_F_HIGH = 0, SA_F_MID = 1, SA_F_LOW = 2, SA_F_AUTO = 3;

// hOn control bytes (ESPH hon_packet.h:62-111; "// 1" there is index 0).
const size_t HON_TARGET = 0;  // set point - 16 (:65)
const size_t HON_VANE_V = 1;  // bits 0..3 (:67)
const size_t HON_FAN = 2;     // fan bits 0..2, special mode 3..4, mode 5..7 (:70-72)
const size_t HON_FLAGS = 4;   // (:76-83)
const size_t HON_POWER = 5;   // (:85-92)
const size_t HON_VANE_H = 7;  // bits 0..2 (:96)
const size_t HON_CLEAN = 9;   // (:103-110)
const uint8_t HON_TEN = 0x01, HON_DISPLAY = 0x02, HON_HALF = 0x04, HON_FAHRENHEIT = 0x20, HON_STERI = 0x80;  // FLAGS
const uint8_t HON_ON = 0x01, HON_HEALTH = 0x02, HON_FAST = 0x08, HON_QUIET = 0x10, HON_SLEEP = 0x20,
              HON_BEEPER_OFF = 0x80;                                                                          // POWER
const uint8_t HON_LOCK_REMOTE = 0x40;                                                                 // POWER (:91)
const uint8_t HON_SELF_CLEAN = 0x10, HON_LIGHT = 0x20;                                                        // CLEAN
// Mode, fan and vane values (ESPH hon_packet.h:7-37, 60).
const uint8_t HON_M_AUTO = 0, HON_M_COOL = 1, HON_M_DRY = 2, HON_M_HEAT = 4, HON_M_FAN = 6;
const uint8_t HON_F_HIGH = 1, HON_F_MID = 2, HON_F_LOW = 3, HON_F_AUTO = 5;
const uint8_t HON_V_AUTO = 0x0C, HON_V_AUTO_SPECIAL = 0x0E, HON_H_AUTO = 7;

// hOn status data: subcommand, control bytes, sensor bytes (ESPH hon_climate.cpp:1060-1061). The sensor block is at
// least 18 bytes (climate.py:41).
const size_t HON_STATUS_MIN = 2 + HAIER_HON_CTL + 18;
// smartAir2 status data is exactly subcommand + control bytes (ESPH smartair2_climate.cpp:391-392).
const size_t SA_STATUS_LEN = 2 + HAIER_SMARTAIR2_CTL;
// hOn sensor bytes (ESPH hon_packet.h:113-127, hon_climate.cpp:66).
const size_t HON_S_ROOM = 0;     // 0.5 C steps
const size_t HON_S_OUTDOOR = 2;  // 1 C steps, offset -64
const size_t HON_S_ERROR = 4;

void setBit(uint8_t &byte, uint8_t mask, bool on) {
  byte = static_cast<uint8_t>(on ? (byte | mask) : (byte & ~mask));
}

// Set point as a count of half degrees.
int halves(float t) { return static_cast<int>(t * 2.0f + 0.5f); }

bool vaneVAuto(uint8_t v) { return v == HON_V_AUTO || v == HON_V_AUTO_SPECIAL; }  // ESPH hon_climate.cpp:26-28

void decodeSmartair2(const uint8_t *c, HaierSettings &s) {
  s.power = c[SA_FLAGS] & SA_POWER;
  switch (c[SA_MODE]) {
    case SA_M_AUTO: s.mode = CL_AUTO; break;
    case SA_M_COOL: s.mode = CL_COOL; break;
    case SA_M_HEAT: s.mode = CL_HEAT; break;
    case SA_M_FAN: s.mode = CL_FAN; break;
    case SA_M_DRY: s.mode = CL_DRY; break;
    default: s.mode = -1; break;
  }
  switch (c[SA_FAN]) {
    case SA_F_AUTO: s.fan = CF_AUTO; break;
    case SA_F_LOW: s.fan = CF_LOW; break;
    case SA_F_MID: s.fan = CF_MEDIUM; break;
    case SA_F_HIGH: s.fan = CF_HIGH; break;
    default: s.fan = -1; break;
  }
  // ESPH smartair2_climate.cpp:523-533: swing byte set = both, else vertical before horizontal.
  if (c[SA_SWING]) s.swing = CS_BOTH;
  else if (c[SA_FLAGS2] & SA_SWING_V) s.swing = CS_VERTICAL;
  else if (c[SA_FLAGS2] & SA_SWING_H) s.swing = CS_HORIZONTAL;
  else s.swing = CS_OFF;
  // ESPH smartair2_climate.cpp:414: offset 16 plus the half degree bit.
  s.target = c[SA_TARGET] + 16.0f + ((c[SA_FLAGS] & SA_HALF) ? 0.5f : 0.0f);
  s.turbo = c[SA_FLAGS2] & SA_TURBO;
  s.quiet = c[SA_FLAGS2] & SA_QUIET;
  s.sleep = false;
  s.health = c[SA_FLAGS] & SA_HEALTH;
  s.tenC = c[SA_FLAGS] & SA_TEN;  // ESPH smartair2_climate.cpp:403
  s.selfClean = false;
  s.steriClean = false;
  s.room = c[SA_ROOM];  // ESPH smartair2_climate.cpp:420
  s.outdoor = NAN;
  s.error = 0;
  s.display = !(c[SA_FLAGS2] & SA_DISPLAY_OFF);  // ESPH smartair2_climate.cpp:460
  s.beeper = false;
  s.fahrenheit = false;  // no set path for these in smartAir2
  s.lockRemote = false;
  s.vaneV = 0;
  s.vaneH = 0;
}

void decodeHon(const uint8_t *c, const uint8_t *sensors, HaierSettings &s, HaierVanes &vanes) {
  s.power = c[HON_POWER] & HON_ON;
  switch (c[HON_FAN] >> 5) {
    case HON_M_AUTO: s.mode = CL_AUTO; break;
    case HON_M_COOL: s.mode = CL_COOL; break;
    case HON_M_DRY: s.mode = CL_DRY; break;
    case HON_M_HEAT: s.mode = CL_HEAT; break;
    case HON_M_FAN: s.mode = CL_FAN; break;
    default: s.mode = -1; break;
  }
  switch (c[HON_FAN] & 0x07) {
    case HON_F_AUTO: s.fan = CF_AUTO; break;
    case HON_F_LOW: s.fan = CF_LOW; break;
    case HON_F_MID: s.fan = CF_MEDIUM; break;
    case HON_F_HIGH: s.fan = CF_HIGH; break;
    default: s.fan = -1; break;
  }
  uint8_t v = c[HON_VANE_V] & 0x0F, h = c[HON_VANE_H] & 0x07;
  bool swingV = vaneVAuto(v), swingH = h == HON_H_AUTO;
  s.swing = swingV ? (swingH ? CS_BOTH : CS_VERTICAL) : (swingH ? CS_HORIZONTAL : CS_OFF);
  if (!swingV) vanes.vertical = v;
  if (!swingH) vanes.horizontal = h;
  s.target = c[HON_TARGET] + 16.0f + ((c[HON_FLAGS] & HON_HALF) ? 0.5f : 0.0f);  // ESPH hon_climate.cpp:1138
  s.turbo = c[HON_POWER] & HON_FAST;
  s.quiet = c[HON_POWER] & HON_QUIET;
  s.sleep = c[HON_POWER] & HON_SLEEP;
  s.health = c[HON_POWER] & HON_HEALTH;
  s.tenC = c[HON_FLAGS] & HON_TEN;  // ESPH hon_climate.cpp:1125
  s.selfClean = c[HON_CLEAN] & HON_SELF_CLEAN;  // ESPH hon_climate.cpp:1204-1209
  s.steriClean = c[HON_FLAGS] & HON_STERI;
  s.room = sensors[HON_S_ROOM] / 2.0f;          // ESPH hon_climate.cpp:1144
  s.outdoor = sensors[HON_S_OUTDOOR] ? static_cast<float>(sensors[HON_S_OUTDOOR]) - 64.0f : NAN;
  s.error = sensors[HON_S_ERROR];
  s.display = c[HON_FLAGS] & HON_DISPLAY;  // ESPH hon_climate.cpp:1185
  s.beeper = false;                        // "beeper_status" is an order of a control frame, not a state
  s.fahrenheit = c[HON_FLAGS] & HON_FAHRENHEIT;
  s.lockRemote = c[HON_POWER] & HON_LOCK_REMOTE;
  s.vaneV = v;
  s.vaneH = h;
}

// ESPH smartair2_climate.cpp:236-387.
void encodeSmartair2(const HaierSettings &have, const HaierSettings &want, uint8_t *c) {
  c[SA_CNTRL] = 0;  // :240
  setBit(c[SA_FLAGS], SA_POWER, want.power);
  if (want.mode != have.mode) {
    switch (want.mode) {
      case CL_AUTO: c[SA_MODE] = SA_M_AUTO; break;
      case CL_COOL: c[SA_MODE] = SA_M_COOL; break;
      case CL_HEAT: c[SA_MODE] = SA_M_HEAT; break;
      case CL_FAN: c[SA_MODE] = SA_M_FAN; break;
      case CL_DRY: c[SA_MODE] = SA_M_DRY; break;
      default: break;
    }
  }
  if (want.fan != have.fan) {
    switch (want.fan) {
      case CF_AUTO: c[SA_FAN] = SA_F_AUTO; break;
      case CF_LOW: c[SA_FAN] = SA_F_LOW; break;
      case CF_MEDIUM: c[SA_FAN] = SA_F_MID; break;
      case CF_HIGH: c[SA_FAN] = SA_F_HIGH; break;
      default: break;
    }
  }
  if (want.swing != have.swing) {
    // :316-338. For "off" the source clears the swing byte and use_swing_bits; the two direction bits are cleared
    // here as well, because the status reads them as swinging while they are set (:523-531).
    c[SA_SWING] = want.swing == CS_BOTH ? 1 : 0;
    if (want.swing == CS_OFF || want.swing == CS_BOTH) setBit(c[SA_FLAGS2], SA_USE_SWING, false);
    setBit(c[SA_FLAGS2], SA_SWING_V, want.swing == CS_VERTICAL);
    setBit(c[SA_FLAGS2], SA_SWING_H, want.swing == CS_HORIZONTAL);
  }
  if (halves(want.target) != halves(have.target)) {  // :341-345
    c[SA_TARGET] = static_cast<uint8_t>(halves(want.target) / 2 - 16);
    setBit(c[SA_FLAGS], SA_HALF, halves(want.target) & 1);
  }
  setBit(c[SA_FLAGS2], SA_TURBO, want.turbo);
  setBit(c[SA_FLAGS2], SA_QUIET, want.quiet);
  setBit(c[SA_FLAGS], SA_TEN, want.tenC);  // as reported unless the command changed it (:350-379)
  setBit(c[SA_FLAGS], SA_HEALTH, want.health);
  setBit(c[SA_FLAGS2], SA_DISPLAY_OFF, !want.display);  // :382
}

// ESPH hon_climate.cpp:668-808.
void encodeHon(const HaierSettings &have, const HaierSettings &want, const HaierVanes &vanes, uint8_t *c) {
  // :672 clears this byte before values are set. The display, half degree, 10 C and Fahrenheit bits are values of the
  // unit's state, so they are carried over; steri clean, intelligence and comfort bits go out as 0.
  c[HON_FLAGS] &= HON_TEN | HON_DISPLAY | HON_HALF | HON_FAHRENHEIT;
  setBit(c[HON_POWER], HON_ON, want.power);
  if (want.mode != have.mode) {
    uint8_t m = 0xFF;
    switch (want.mode) {
      case CL_AUTO: m = HON_M_AUTO; break;
      case CL_COOL: m = HON_M_COOL; break;
      case CL_DRY: m = HON_M_DRY; break;
      case CL_HEAT: m = HON_M_HEAT; break;
      case CL_FAN: m = HON_M_FAN; break;
      default: break;
    }
    if (m != 0xFF) c[HON_FAN] = static_cast<uint8_t>((c[HON_FAN] & 0x1F) | (m << 5));
  }
  if (want.fan != have.fan) {
    uint8_t f = 0;
    switch (want.fan) {
      case CF_AUTO: f = HON_F_AUTO; break;
      case CF_LOW: f = HON_F_LOW; break;
      case CF_MEDIUM: f = HON_F_MID; break;
      case CF_HIGH: f = HON_F_HIGH; break;
      default: break;
    }
    if (f) c[HON_FAN] = static_cast<uint8_t>((c[HON_FAN] & ~0x07) | f);
  }
  if (want.swing != have.swing) {  // :730-747
    bool v = want.swing == CS_VERTICAL || want.swing == CS_BOTH;
    bool h = want.swing == CS_HORIZONTAL || want.swing == CS_BOTH;
    c[HON_VANE_V] = static_cast<uint8_t>((c[HON_VANE_V] & ~0x0F) | (v ? HON_V_AUTO : vanes.vertical));
    c[HON_VANE_H] = static_cast<uint8_t>((c[HON_VANE_H] & ~0x07) | (h ? HON_H_AUTO : vanes.horizontal));
  }
  // A chosen airflow position (:775-790, never together with the swing of that direction).
  if (want.vaneV != have.vaneV && !vaneVAuto(want.vaneV))
    c[HON_VANE_V] = static_cast<uint8_t>((c[HON_VANE_V] & ~0x0F) | want.vaneV);
  if (want.vaneH != have.vaneH && want.vaneH != HON_H_AUTO)
    c[HON_VANE_H] = static_cast<uint8_t>((c[HON_VANE_H] & ~0x07) | want.vaneH);
  if (halves(want.target) != halves(have.target)) {  // :749-753
    c[HON_TARGET] = static_cast<uint8_t>(halves(want.target) / 2 - 16);
    setBit(c[HON_FLAGS], HON_HALF, halves(want.target) & 1);
  }
  setBit(c[HON_POWER], HON_FAST, want.turbo);
  setBit(c[HON_POWER], HON_QUIET, want.quiet);
  setBit(c[HON_POWER], HON_SLEEP, want.sleep);
  setBit(c[HON_FLAGS], HON_TEN, want.tenC);  // as reported unless the command changed it (:763-770)
  setBit(c[HON_POWER], HON_HEALTH, want.health);
  setBit(c[HON_POWER], HON_BEEPER_OFF, !want.beeper);  // 1 = no beep, set on every control frame (hon_packet.h:92)
  setBit(c[HON_FLAGS], HON_DISPLAY, want.display);
  setBit(c[HON_FLAGS], HON_FAHRENHEIT, want.fahrenheit);
  setBit(c[HON_POWER], HON_LOCK_REMOTE, want.lockRemote);
}

}  // namespace

// ESPH hon_climate.cpp:1586-1602: the last status' control bytes with these fields set.
void haierEncodeSelfClean(uint8_t *ctl) {
  setBit(ctl[HON_CLEAN], HON_SELF_CLEAN, true);
  setBit(ctl[HON_CLEAN], HON_LIGHT, false);
  setBit(ctl[HON_FLAGS], HON_STERI, false);
  ctl[HON_TARGET] = 0x06;
  ctl[HON_VANE_V] = static_cast<uint8_t>((ctl[HON_VANE_V] & ~0x0F) | HAIER_VANE_V_CENTER);
  ctl[HON_VANE_H] = static_cast<uint8_t>((ctl[HON_VANE_H] & ~0x07) | HAIER_VANE_H_CENTER);
  setBit(ctl[HON_POWER], HON_ON, true);
  ctl[HON_FAN] = static_cast<uint8_t>((ctl[HON_FAN] & 0x1F) | (HON_M_DRY << 5));
  setBit(ctl[HON_POWER], HON_BEEPER_OFF, true);  // on every control frame (hon_packet.h:92)
}

// The source uses the table of CRC-16/ARC (HP transport/haier_frame.cpp:14-66), start value 0 (:12). This bitwise
// loop with the reflected polynomial 0xA001 gives the same values without the 512-byte table.
uint16_t haierCrc16(const uint8_t *d, size_t n, uint16_t crc) {
  for (size_t i = 0; i < n; i++) {
    crc ^= d[i];
    for (int b = 0; b < 8; b++)
      crc = (crc & 1) ? static_cast<uint16_t>((crc >> 1) ^ 0xA001) : static_cast<uint16_t>(crc >> 1);
  }
  return crc;
}

size_t haierBuild(uint8_t type, const uint8_t *data, size_t n, bool crc, uint8_t *out) {
  if (n > HAIER_MAX_DATA) return 0;
  uint8_t head[HAIER_MIN_LEN] = {static_cast<uint8_t>(HAIER_MIN_LEN + n),
                                 static_cast<uint8_t>(crc ? HAIER_CRC_FLAG : 0), 0, 0, 0, 0, 0, type};
  size_t pos = 0;
  out[pos++] = HAIER_SEPARATOR;
  out[pos++] = HAIER_SEPARATOR;
  uint8_t sum = 0;
  auto put = [&](uint8_t b) {
    out[pos++] = b;
    if (b == HAIER_SEPARATOR) out[pos++] = HAIER_STUFF;
  };
  // Header from LEN on, then data: written out and summed as one block.
  for (size_t i = 0; i < HAIER_MIN_LEN + n; i++) {
    uint8_t b = i < HAIER_MIN_LEN ? head[i] : data[i - HAIER_MIN_LEN];
    put(b);
    sum = static_cast<uint8_t>(sum + b + (b == HAIER_SEPARATOR ? HAIER_STUFF : 0));
  }
  put(sum);
  if (crc) {  // high byte first (HP transport/haier_frame.cpp:362-367)
    uint16_t c = haierCrc16(data, n, haierCrc16(head, HAIER_MIN_LEN));
    put(static_cast<uint8_t>(c >> 8));
    put(static_cast<uint8_t>(c & 0xFF));
  }
  return pos;
}

int haierUnstuff(const uint8_t *in, size_t n, uint8_t *out) {
  size_t len = 0;
  for (size_t i = 0; i < n; i++) {
    out[len++] = in[i];
    if (in[i] != HAIER_SEPARATOR) continue;
    if (i + 1 >= n || in[i + 1] != HAIER_STUFF) return -1;
    i++;
  }
  return static_cast<int>(len);
}

bool haierFrameValid(const uint8_t *f, size_t n) {
  if (n <= HAIER_OFS_DATA || f[0] != HAIER_SEPARATOR || f[1] != HAIER_SEPARATOR) return false;
  size_t len = f[HAIER_OFS_LEN];
  if (len < HAIER_MIN_LEN || len > HAIER_MAX_LEN) return false;
  bool crc = f[HAIER_OFS_FLAGS] & HAIER_CRC_FLAG;
  if (n != 2 + len + 1 + (crc ? 2 : 0)) return false;
  uint8_t sum = 0;
  for (size_t i = 2; i < 2 + len; i++)
    sum = static_cast<uint8_t>(sum + f[i] + (f[i] == HAIER_SEPARATOR ? HAIER_STUFF : 0));
  if (sum != f[2 + len]) return false;
  return !crc || haierCrc16(f + 2, len) == static_cast<uint16_t>((f[n - 2] << 8) | f[n - 1]);
}

void HaierReceiver::restart() {
  len_ = 0;
  starts_ = 0;
  stuffDue_ = false;
  done_ = false;
}

void HaierReceiver::drop() {
  if (!done_) junk_ += len_ + starts_;
  restart();
}

size_t HaierReceiver::total() const {
  if (len_ <= HAIER_OFS_FLAGS) return 0;
  return 2 + buf_[HAIER_OFS_LEN] + 1 + ((buf_[HAIER_OFS_FLAGS] & HAIER_CRC_FLAG) ? 2 : 0);
}

bool HaierReceiver::finish() {
  if (haierFrameValid(buf_, len_)) {
    done_ = true;
    return true;
  }
  junk_ += len_;
  restart();
  return false;
}

bool HaierReceiver::push(uint8_t b) {
  if (done_) restart();
  if (len_ == 0) {  // looking for FF FF LEN
    if (b == HAIER_SEPARATOR) {
      if (starts_ < 2) starts_++;
      else junk_++;
      return false;
    }
    if (starts_ < 2 || b < HAIER_MIN_LEN || b > HAIER_MAX_LEN) {
      junk_ += starts_ + 1u;
      starts_ = 0;
      return false;
    }
    buf_[0] = buf_[1] = HAIER_SEPARATOR;
    buf_[2] = b;
    len_ = 3;
    starts_ = 0;
    return false;
  }
  if (stuffDue_) {
    stuffDue_ = false;
    size_t t = total();
    bool crcHigh = t && (buf_[HAIER_OFS_FLAGS] & HAIER_CRC_FLAG) && len_ == t - 1;
    if (crcHigh) {
      // Some units send the CRC without the 55 (HP transport/protocol_transport.cpp:255-262). A 55 here is the low
      // byte only when the CRC of the frame is FF55; the source settles it by the CRC value too.
      if (b == HAIER_STUFF && haierCrc16(buf_ + 2, buf_[HAIER_OFS_LEN]) != 0xFF55) return false;
    } else if (b == HAIER_STUFF) {
      return t && len_ == t ? finish() : false;
    } else {
      // FF without its 55: the frame is broken. FF FF is the start of a new one.
      junk_ += len_;
      restart();
      if (b == HAIER_SEPARATOR) starts_ = 2;
      else junk_++;
      return false;
    }
  }
  buf_[len_++] = b;
  size_t t = total();
  if (b == HAIER_SEPARATOR) {
    // An FF as the very last CRC byte completes the frame at once; its 55, if any, is then skipped as junk.
    if (t && len_ == t && (buf_[HAIER_OFS_FLAGS] & HAIER_CRC_FLAG)) return finish();
    stuffDue_ = true;
    return false;
  }
  return t && len_ == t ? finish() : false;
}

bool haierDecodeStatus(bool hon, const uint8_t *data, size_t n, HaierSettings &s, uint8_t *ctl, HaierVanes &vanes) {
  if (hon ? n < HON_STATUS_MIN : n != SA_STATUS_LEN) return false;
  if (hon) {
    memcpy(ctl, data + 2, HAIER_HON_CTL);
    decodeHon(ctl, data + 2 + HAIER_HON_CTL, s, vanes);
  } else {
    memcpy(ctl, data + 2, HAIER_SMARTAIR2_CTL);
    decodeSmartair2(ctl, s);
  }
  return true;
}

void haierEncodeControl(bool hon, const HaierSettings &have, const HaierSettings &want, const HaierVanes &vanes,
                        uint8_t *ctl) {
  if (hon) encodeHon(have, want, vanes, ctl);
  else encodeSmartair2(have, want, ctl);
}
