// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// midea_frame.cpp - Midea UART frames: build, check, decode. Sources are cited as file:line of dudanov/MideaUART
// (MIT license); see midea_frame.h for the frame layout.
#include "midea_frame.h"
#include <cmath>
#include <string.h>

namespace {

// Byte / bit table of the status data (C0 ...) and of the set data (40 ...); the number is the data byte index.
// include/Appliance/AirConditioner/StatusData.h:88-136, src/Appliance/AirConditioner/StatusData.cpp:7-49.
const uint8_t B1_POWER = 0x01;          // byte 1: unit is on
const uint8_t B1_SET_ALWAYS = 0x02;     // byte 1 of a set frame: always 1
const uint8_t B1_BEEP = 0x40;           // byte 1 of a set frame: the unit beeps
const uint8_t B2_CODE = 0x0F;           // byte 2: set point as degrees - 16
const uint8_t B2_HALF = 0x10;           // byte 2: add half a degree
const uint8_t B2_MODE_SHIFT = 5;        // byte 2 bits 5..7: mode
const uint8_t B7_SWING = 0x0F;          // byte 7: swing nibble
const uint8_t B7_SET_HIGH = 0x30;       // byte 7 of a set frame: upper nibble sent with a swing change
const uint8_t B8_TURBO = 0x20;          // byte 8: turbo
const uint8_t B9_ECO_REPORTED = 0x10;   // byte 9 of a status reply: eco is on
const uint8_t B9_ECO_REQUESTED = 0x80;  // byte 9 of a set frame: switch eco on
const uint8_t B10_SLEEP = 0x01;         // byte 10: sleep
const uint8_t B10_TURBO = 0x02;         // byte 10: turbo, second bit
const uint8_t B10_FAHRENHEIT = 0x04;    // byte 10: the unit shows Fahrenheit
const uint8_t B13_DEGREES = 0x1F;       // byte 13 of a status reply: set point as degrees - 12, 0 = not used
const uint8_t B18_DEGREES = 0x1F;       // byte 18 of a set frame: set point as degrees - 12
const uint8_t B21_FREEZE = 0x80;        // byte 21: freeze protection

// A status reply must hold data bytes 0..10 (a set frame starts from bytes 1..10, StatusData.h:75) and after them the
// check byte that ends the data (include/Frame/FrameData.h:28).
const size_t STATUS_MIN_DATA = 13;

// Capability reply data: B5, record count, the records, check byte. A record is its id (low byte first), the number
// of value bytes and the values (src/Appliance/AirConditioner/Capabilities.cpp:36-49). The source reads nothing from
// data shorter than 14 bytes (:70-71).
const size_t CAPS_MIN_DATA = 14;
const size_t CAPS_RECORD_HEADER = 3;
// Self clean (Capabilities.cpp:17, on when the value is 1, :96-97) and the ids of MIDEA_PROP_* for breeze away, anion
// and the swing angles (msmart-ng command.py:609, 613 and its SWING_*_ANGLE readers; midea-local message.py:1794-1812).
// All five were reported with value 1 in the MRCOOL capture 2026-12-27.
const uint16_t CAPS_ID_TEMPERATURES = 0x0225;  // Capabilities.cpp:32
const size_t CAPS_TEMPERATURES_SIZE = 6;       // values needed (:251)
#ifdef MSB_TELEMETRY
// Filter reminder and humidity (msmart-ng command.py, CapabilityId FILTER_REMIND and HUMIDITY). The MRCOOL lists the
// humidity record with value 0 (measured on an MRCOOL unit, 2026-12-28, and test_midea.cpp CAP_B5_1): no such function.
const uint16_t CAPS_ID_FILTER_REMIND = 0x0217;
const uint16_t CAPS_ID_HUMIDITY = 0x021F;
#endif

// A temperature byte counts half degrees from -25 C (byte 50 = 0 C); tenths is the unit's extra decimal digit
// (StatusData.cpp:28-37). Worked in tenths of a degree on the magnitude, the sign is put back at the end:
//   Celsius with a decimal digit : whole degrees plus that many tenths
//   otherwise a digit of 5 or more: whole degrees plus one half
//   otherwise                     : the half-degree count as it is
// A byte of 0xFF, indoor or outdoor, is "no reading", whatever the tenths say: midea-local midealocal/devices/ac/
// message.py:1546 (parse_temperature gives None for 255; the C0 status reads both bytes through it, :2006-2013) and
// mac-zhou midea-msmart msmart/device/AC/appliance.py:187 and :190. The MRCOOL sent it as outdoor byte while off after
// a self clean, which without this rule reads 102.5 C.
float temperature(uint8_t raw, uint8_t tenths, bool fahrenheit) {
  if (raw == 0xFF) return NAN;
  int halves = static_cast<int>(raw) - 50;
  int magnitude = halves < 0 ? -halves : halves;
  int wholeTenths = (magnitude / 2) * 10;
  int result = magnitude * 5;
  if (!fahrenheit && tenths > 0) result = wholeTenths + tenths;
  else if (tenths >= 5) result = wholeTenths + 5;
  return static_cast<float>(halves < 0 ? -result : result) / 10.0f;
}

// Write the set point into set data. It is rounded to a count of half degrees; byte 18 takes the whole degrees - 12,
// byte 2 the half-degree bit and, for units that read only byte 2, degrees - 16 where that is 1..14 and else 1
// (StatusData.cpp:18-26). So 16 C travels as 4 in byte 18, with 1 (not 0) in the byte 2 field, as the source sends it.
void encodeTarget(uint8_t *d, float target) {
  int halves = static_cast<int>(target * 2.0f + 0.5f);
  int degrees = halves / 2;
  int code = degrees - 16;
  if (code < 1 || code > 14) code = 1;
  d[18] = static_cast<uint8_t>((d[18] & ~B18_DEGREES) | ((degrees - 12) & B18_DEGREES));
  d[2] = static_cast<uint8_t>((d[2] & ~(B2_CODE | B2_HALF)) | code | ((halves & 1) ? B2_HALF : 0));
}

// One preset at a time: every preset bit of the set data is written, on for the chosen preset and off for the others
// (StatusData.cpp:74-97, StatusData.h:122-136).
void encodePreset(uint8_t *d, uint8_t preset) {
  bool turbo = preset == MP_TURBO;
  d[8] = static_cast<uint8_t>((d[8] & ~B8_TURBO) | (turbo ? B8_TURBO : 0));
  d[9] = static_cast<uint8_t>((d[9] & ~B9_ECO_REQUESTED) | (preset == MP_ECO ? B9_ECO_REQUESTED : 0));
  d[10] = static_cast<uint8_t>((d[10] & ~(B10_SLEEP | B10_TURBO)) | (preset == MP_SLEEP ? B10_SLEEP : 0) |
                               (turbo ? B10_TURBO : 0));
  d[21] = static_cast<uint8_t>((d[21] & ~B21_FREEZE) | (preset == MP_FREEZE_PROTECTION ? B21_FREEZE : 0));
}

#ifdef MSB_TELEMETRY
bool groupServed(uint8_t group) {
  for (uint8_t g : MIDEA_GROUPS)
    if (g == group) return true;
  return false;
}

// The last data byte of a group reply: a CRC-8 over the bytes before it, or their 2's-complement sum (msmart-ng
// command.py, Response.validate: "some devices use a CRC, others a 2nd checksum").
bool groupCheckValid(const uint8_t *d, size_t dn) {
  uint8_t sum = 0;
  for (size_t i = 0; i + 1 < dn; i++) sum += d[i];
  return d[dn - 1] == mideaCrc8(d, dn - 1) || d[dn - 1] == static_cast<uint8_t>(~sum + 1);
}

// A temperature byte of group 1 that carries no reading: 0xFF, as in the status (temperature() above), and 0, what a
// reply filled with zeros holds where the unit has no sensor behind the byte.
bool noGroupReading(uint8_t raw) { return raw == 0 || raw == 0xFF; }

// A coil temperature byte of group 1: half degrees above zero (msmart-ng command.py, group 1).
float groupTemperature(uint8_t raw, int zero) {
  return noGroupReading(raw) ? NAN : (static_cast<int>(raw) - zero) / 2.0f;
}
#endif

}  // namespace

// Table-driven in the source with CRC8_854_TABLE (src/Frame/FrameData.cpp:18-39), start value 0. That table is the
// reflected CRC-8 with polynomial 0x31 (0x8C reflected); this bitwise loop gives the same table entries (checked
// entry by entry against the source table by the test oracle) and saves the 256-byte table.
uint8_t mideaCrc8(const uint8_t *d, size_t n) {
  uint8_t crc = 0;
  for (size_t i = 0; i < n; i++) {
    crc ^= d[i];
    for (int b = 0; b < 8; b++) crc = (crc & 1) ? static_cast<uint8_t>((crc >> 1) ^ 0x8C) : static_cast<uint8_t>(crc >> 1);
  }
  return crc;
}

// The source's receiver (src/Appliance/ApplianceBase.cpp:30-48) takes a frame that starts with AA, has a length byte
// above 10, is length + 1 bytes long and whose bytes from the length byte to CS sum to 0 (Frame.h:19, Frame.cpp:14-20).
bool mideaFrameValid(const uint8_t *f, size_t n) {
  if (n < 2 || f[0] != MIDEA_START || f[MIDEA_OFS_LENGTH] <= MIDEA_OFS_DATA) return false;
  if (n != static_cast<size_t>(f[MIDEA_OFS_LENGTH]) + 1) return false;
  uint8_t sum = 0;
  for (size_t i = MIDEA_OFS_LENGTH; i < n; i++) sum += f[i];
  return sum == 0;
}

// Frame.h:14 (header bytes), Frame.cpp:6-12 (length, sync, checksum).
size_t mideaBuildFrame(uint8_t *out, uint8_t type, uint8_t proto, const uint8_t *data, size_t n) {
  size_t len = MIDEA_OFS_DATA + n;  // the length byte: all bytes before CS
  if (len > 255) return 0;
  out[0] = MIDEA_START;
  out[MIDEA_OFS_LENGTH] = static_cast<uint8_t>(len);
  out[MIDEA_OFS_APPTYPE] = MIDEA_APP_AC;
  out[MIDEA_OFS_SYNC] = static_cast<uint8_t>(len ^ MIDEA_APP_AC);
  out[4] = out[5] = out[6] = out[7] = 0x00;
  out[MIDEA_OFS_PROTOCOL] = proto;
  out[MIDEA_OFS_TYPE] = type;
  memcpy(out + MIDEA_OFS_DATA, data, n);
  uint8_t cs = 0;
  for (size_t i = MIDEA_OFS_LENGTH; i < len; i++) cs -= out[i];
  out[len] = cs;
  return len + 1;
}

// QueryStateData (include/Appliance/AirConditioner/StatusData.h:142-144): 41 81 00 FF 03 FF 00 02, twelve 00, 03,
// message id, CRC-8. Sent as DEVICE_QUERY (src/Appliance/AirConditioner/AirConditioner.cpp:175-182).
size_t mideaBuildQuery(uint8_t *out, uint8_t msgId, uint8_t proto) {
  uint8_t d[23] = {0x41, 0x81, 0x00, 0xFF, 0x03, 0xFF, 0x00, 0x02};  // bytes 8..19 stay 00
  d[20] = 0x03;
  d[21] = msgId;
  d[22] = mideaCrc8(d, 22);
  return mideaBuildFrame(out, MIDEA_T_QUERY, proto, d, sizeof(d));
}

// GetCapabilitiesData B5 01 11 and GetCapabilitiesSecondData B5 01 01 00, each closed by its CRC-8
// (include/Appliance/AirConditioner/StatusData.h:161-169), sent as DEVICE_QUERY (AirConditioner.cpp:151, 158).
size_t mideaBuildCapabilityQuery(uint8_t *out, bool second, uint8_t proto) {
  uint8_t d[5] = {MIDEA_ID_CAPABILITIES, 0x01, 0x11};
  size_t n = 3;
  if (second) {
    d[2] = 0x01;
    d[n++] = 0x00;
  }
  d[n] = mideaCrc8(d, n);
  return mideaBuildFrame(out, MIDEA_T_QUERY, proto, d, n + 1);
}

// Records are walked while the reply announces more of them and one still fits before the check byte
// (Capabilities.cpp:51, 73-77); a record that claims more bytes than are left ends the walk. Two bytes left over with
// a nonzero first one mean that a follow-up request is wanted (:53, 267-269).
bool mideaParseCapabilities(const uint8_t *f, size_t n, MideaCaps &caps, bool &more) {
  more = false;
  if (!mideaFrameValid(f, n)) return false;
  const uint8_t *d = f + MIDEA_OFS_DATA;
  size_t dn = f[MIDEA_OFS_LENGTH] - MIDEA_OFS_DATA;
  if (d[0] != MIDEA_ID_CAPABILITIES) return false;
  if (dn < CAPS_MIN_DATA) return true;

  size_t at = 2;
  size_t end = dn - 1;  // the check byte
  for (uint8_t left = d[1]; left && end - at >= CAPS_RECORD_HEADER; left--) {
    uint16_t id = static_cast<uint16_t>(d[at] | (d[at + 1] << 8));
    size_t size = d[at + 2];
    if (size > end - at - CAPS_RECORD_HEADER) break;
    const uint8_t *v = d + at + CAPS_RECORD_HEADER;
    if (id == MIDEA_PROP_SELF_CLEAN && size >= 1) {
      caps.activeClean = v[0] == 1;
    } else if (id == MIDEA_PROP_BREEZE_AWAY && size >= 1) {
      caps.breezeAway = v[0] == 1;
    } else if (id == MIDEA_PROP_ANION && size >= 1) {
      caps.anion = v[0] == 1;
    } else if (id == MIDEA_PROP_SWING_ANGLE_V && size >= 1) {
      caps.swingAngleV = v[0] == 1;
    } else if (id == MIDEA_PROP_SWING_ANGLE_H && size >= 1) {
      caps.swingAngleH = v[0] == 1;
#ifdef MSB_TELEMETRY
    } else if (id == CAPS_ID_FILTER_REMIND && size >= 1) {
      caps.filterReminder = v[0] == 1 || v[0] == 2 || v[0] == 4;  // msmart-ng command.py, "filter_notice"
    } else if (id == CAPS_ID_HUMIDITY && size >= 1) {
      caps.targetHumidity = v[0] == 2 || v[0] == 3;  // msmart-ng command.py, "humidity_manual_set"
    } else if (id == MIDEA_PROP_FRESH_AIR && size >= 1) {
      caps.freshAir = v[0] == 1;
    } else if (id == MIDEA_PROP_JET_COOL && size >= 1) {
      caps.jetCool = v[0] >= 1 && v[0] <= 4;
    } else if (id == MIDEA_PROP_OUTDOOR_SILENT && size >= 1) {
      caps.outdoorSilent = v[0] >= 1 && v[0] <= 3 ? v[0] : 0;
    } else if (id == MIDEA_PROP_GEAR && size >= 1) {
      caps.gear = v[0] >= 1 && v[0] <= 3 ? v[0] : 0;
    } else if (id == MIDEA_PROP_IECO && size >= 1) {
      // Start and end value (msmart-ng command.py, ieco_cool and ieco_heat; a missing end counts as 0).
      const uint8_t start = v[0], last = size >= 2 ? v[1] : 0;
      caps.iecoCool = start == 1 || start == 3 || start == 8 || last == 1 || last == 2 || last == 8;
      caps.iecoHeat = start == 3 || start == 4 || start == 8 || last == 2 || last == 3 || last == 8;
      caps.ieco = caps.iecoCool || caps.iecoHeat;
#endif
    } else if (id == CAPS_ID_TEMPERATURES && size >= CAPS_TEMPERATURES_SIZE) {
      // Half degrees: min and max for cool, then auto, then heat (Capabilities.cpp:250-257).
      caps.cool = MideaRange{v[0] * 0.5f, v[1] * 0.5f};
      caps.autom = MideaRange{v[2] * 0.5f, v[3] * 0.5f};
      caps.heat = MideaRange{v[4] * 0.5f, v[5] * 0.5f};
      caps.temperatures = true;
    }
    at += CAPS_RECORD_HEADER + size;
  }
  more = end - at == 2 && d[at] != 0;
  return true;
}

// Requests have no result byte: id, length, value (msmart-ng command.py:455-500).
#ifdef MSB_TELEMETRY
size_t mideaBuildPropertySet(uint8_t *out, uint8_t msgId, uint8_t proto, const MideaProp *p, size_t n) {
  uint8_t d[MIDEA_PROP_DATA_MAX] = {MIDEA_ID_PROP_SET};
  size_t need = 2 + 2;  // the id and the count, then the message id and the CRC-8
  for (size_t i = 0; i < n; i++) {
    if (p[i].len > MIDEA_PROP_VALUE_MAX) return 0;
    need += 3 + p[i].len;
    if (need > sizeof(d)) return 0;
  }
  d[1] = static_cast<uint8_t>(n);
  size_t at = 2;
  for (size_t i = 0; i < n; i++) {
    d[at++] = static_cast<uint8_t>(p[i].id & 0xFF);
    d[at++] = static_cast<uint8_t>(p[i].id >> 8);
    d[at++] = p[i].len;
    memcpy(d + at, p[i].value, p[i].len);
    at += p[i].len;
  }
  d[at++] = msgId;
  d[at] = mideaCrc8(d, at);
  return mideaBuildFrame(out, MIDEA_T_CONTROL, proto, d, at + 1);
}
#else
size_t mideaBuildPropertySet(uint8_t *out, uint8_t msgId, uint8_t proto, const MideaProp *p, size_t n) {
  uint8_t d[24] = {MIDEA_ID_PROP_SET};
  if (2 + 4 * n + 2 > sizeof(d)) return 0;
  d[1] = static_cast<uint8_t>(n);
  size_t at = 2;
  for (size_t i = 0; i < n; i++) {
    d[at++] = static_cast<uint8_t>(p[i].id & 0xFF);
    d[at++] = static_cast<uint8_t>(p[i].id >> 8);
    d[at++] = 1;
    d[at++] = p[i].value;
  }
  d[at++] = msgId;
  d[at] = mideaCrc8(d, at);
  return mideaBuildFrame(out, MIDEA_T_CONTROL, proto, d, at + 1);
}
#endif

size_t mideaBuildPropertyQuery(uint8_t *out, uint8_t msgId, uint8_t proto, uint16_t id) {
  uint8_t d[6] = {MIDEA_ID_PROP_QUERY, 0x01, static_cast<uint8_t>(id & 0xFF), static_cast<uint8_t>(id >> 8), msgId};
  d[5] = mideaCrc8(d, 5);
  return mideaBuildFrame(out, MIDEA_T_QUERY, proto, d, sizeof(d));
}

#ifdef MSB_TELEMETRY
size_t mideaBuildGroupQuery(uint8_t *out, uint8_t msgId, uint8_t proto, uint8_t group) {
  if (!groupServed(group)) return 0;
  uint8_t d[22] = {0x41, 0x21, 0x01, static_cast<uint8_t>(0x40 | group)};  // bytes 4..19 stay 00
  d[20] = msgId;
  d[21] = mideaCrc8(d, 21);
  return mideaBuildFrame(out, MIDEA_T_QUERY, proto, d, sizeof(d));
}

bool mideaParseGroupReply(const uint8_t *f, size_t n, uint8_t group, MideaGroupData &out) {
  if (!groupServed(group) || !mideaFrameValid(f, n) || f[MIDEA_OFS_TYPE] != MIDEA_T_QUERY) return false;
  const uint8_t *d = f + MIDEA_OFS_DATA;
  const size_t dn = f[MIDEA_OFS_LENGTH] - MIDEA_OFS_DATA;
  // The last data byte that is read in each group; the message id and the check byte come after it.
  const size_t last = group == 1 ? 14 : group == 2 ? 5 : group == 5 ? 10 : 11;
  if (dn < last + 3 || d[0] != MIDEA_ID_GROUP || (d[3] & 0x0F) != group || !groupCheckValid(d, dn)) return false;
  // Offsets and scales: reference/MIDEA_GROUPS.md.
  if (group == 1) {
    out.compressorHz = d[4];
    out.compressorTargetHz = d[5];
    out.compressorAmps = d[7];
    out.supplyVolts = d[8];
    out.coilIndoor = groupTemperature(d[11], 30);
    out.coilOutdoor = groupTemperature(d[12], 50);
    out.discharge = noGroupReading(d[14]) ? NAN : static_cast<float>(d[14]);
  } else if (group == 2) {
    out.indoorFanTargetRpm = static_cast<uint16_t>(d[4] * 8);
    out.indoorFanRpm = static_cast<uint16_t>(d[5] * 8);
  } else if (group == 5) {
    out.humidity = d[4];
    out.defrost = d[10] != 0;
    out.outdoorFanRpm = static_cast<uint16_t>(d[8] * 8);
  } else {
    out.outdoorPowerW = static_cast<uint16_t>(d[10] | (d[11] << 8));
  }
  return true;
}
#endif

bool mideaParsePropertyReply(const uint8_t *f, size_t n, MideaPropEntry *out, size_t max, size_t &count,
                             uint8_t &kind) {
  count = 0;
  if (!mideaFrameValid(f, n)) return false;
  const uint8_t *d = f + MIDEA_OFS_DATA;
  size_t dn = f[MIDEA_OFS_LENGTH] - MIDEA_OFS_DATA;
  if (dn < 4 || (d[0] != MIDEA_ID_PROP_SET && d[0] != MIDEA_ID_PROP_QUERY)) return false;
  if (mideaCrc8(d, dn - 1) != d[dn - 1]) return false;
  kind = d[0];
  size_t at = 2;
  const size_t end = dn - 2;  // message id and CRC-8 close the data
  for (uint8_t left = d[1]; left && count < max && end - at >= 4; left--) {
    const size_t size = d[at + 3];
    if (size > end - at - 4) break;
    out[count++] = MideaPropEntry{static_cast<uint16_t>(d[at] | (d[at + 1] << 8)), d[at + 2],
                                  static_cast<uint8_t>(size), static_cast<uint8_t>(size ? d[at + 4] : 0)
#ifdef MSB_TELEMETRY
                                  , static_cast<uint8_t>(size >= 2 ? d[at + 5] : 0)
#endif
    };
    at += 4 + size;
  }
  return true;
}

// Set data: 40, four fixed bytes (StatusData.h:69-71), with bytes 1..10 then taken from the last status reply
// (StatusData.h:75); each wanted field is written into its bits and the CRC-8 closes it.
size_t mideaBuildSet(const MideaSet &s, uint8_t *out) {
  uint8_t d[25] = {0x40, 0x00, 0x00, 0x00, 0x7F, 0x7F};  // bytes 6..23 stay 00; byte 24 is the CRC
  memcpy(d + 1, s.status, sizeof(s.status));
  if (s.mode == MM_OFF) {
    d[1] &= static_cast<uint8_t>(~B1_POWER);  // off keeps the mode bits (StatusData.cpp:42-49)
  } else {
    d[1] |= B1_POWER;
    d[2] = static_cast<uint8_t>((d[2] & ((1u << B2_MODE_SHIFT) - 1)) | (s.mode << B2_MODE_SHIFT));
  }
  if (!std::isnan(s.target)) encodeTarget(d, s.target);
  if (s.fan >= 0) d[3] = static_cast<uint8_t>(s.fan);                                   // StatusData.h:88
  if (s.swing >= 0) d[7] = static_cast<uint8_t>(B7_SET_HIGH | (s.swing & B7_SWING));    // StatusData.h:92
  encodePreset(d, s.preset);
  d[1] = static_cast<uint8_t>((d[1] & ~B1_BEEP) | B1_SET_ALWAYS | (s.beeper ? B1_BEEP : 0));  // StatusData.h:110-113
  d[24] = mideaCrc8(d, 24);
  return mideaBuildFrame(out, MIDEA_T_CONTROL, s.proto, d, sizeof(d));
}

// NetworkNotifyData (include/Frame/FrameData.h:43-50, src/Frame/FrameData.cpp:48-53): 01 01 00 00 00 00 00 FF 01 and
// eleven 00; byte 2 = signal level, bytes 3..6 = IP from its last part to its first, byte 8 bit 0 set when not
// connected; then CRC-8 (src/Appliance/ApplianceBase.cpp:181-186).
size_t mideaBuildNetwork(uint8_t *out, uint8_t type, uint8_t proto, bool connected, uint8_t signal,
                         const uint8_t ip[4]) {
  uint8_t d[21] = {0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0x01};  // bytes 9..19 stay 00
  d[8] = connected ? 0x00 : 0x01;
  d[2] = signal;
  d[3] = ip[3];
  d[4] = ip[2];
  d[5] = ip[1];
  d[6] = ip[0];
  d[20] = mideaCrc8(d, 20);
  return mideaBuildFrame(out, type, proto, d, sizeof(d));
}

// Level 4 above -63 dBm, 3 above -75, 2 above -88, else 1 (src/Appliance/ApplianceBase.cpp:122-131).
uint8_t mideaSignalLevel(int32_t dbm) {
  static const int8_t ABOVE[] = {-88, -75, -63};
  uint8_t level = 1;
  for (int8_t limit : ABOVE)
    if (dbm > limit) level++;
  return level;
}

// Data byte 0 is C0. The data length is the length byte minus 10 (include/Frame/Frame.h:17); its last two bytes are
// the message id and the check byte, so a field exists only at an index below those. A reply without bytes 0..10 is not
// a status; the later fields are read only where the reply has them, a temperature it does not have is NAN.
bool mideaParseStatus(const uint8_t *f, size_t n, MideaStatus &s) {
  if (!mideaFrameValid(f, n)) return false;
  const uint8_t *d = f + MIDEA_OFS_DATA;
  size_t dn = f[MIDEA_OFS_LENGTH] - MIDEA_OFS_DATA;
  if (d[0] != MIDEA_ID_STATUS || dn < STATUS_MIN_DATA) return false;  // FrameData.h:21
  size_t fields = dn - 2;

  s.power = (d[1] & B1_POWER) != 0;
  s.mode = static_cast<uint8_t>(d[2] >> B2_MODE_SHIFT);

  // StatusData.cpp:7-16: byte 13, where used, replaces the whole degrees of byte 2.
  uint8_t degrees = static_cast<uint8_t>((d[2] & B2_CODE) + 16);
  if (fields > 13 && (d[13] & B13_DEGREES)) degrees = static_cast<uint8_t>((d[13] & B13_DEGREES) + 12);
  s.target = static_cast<float>(degrees) + ((d[2] & B2_HALF) ? 0.5f : 0.0f);

  // StatusData.cpp:51-60: some units report 30 for low and 50 for medium.
  s.fan = d[3] == 30 ? MIDEA_FAN_LOW : d[3] == 50 ? MIDEA_FAN_MEDIUM : d[3];
  s.swing = d[7] & B7_SWING;

  // StatusData.cpp:36-37: byte 11 indoor, byte 12 outdoor; byte 15 holds their tenths (low and high nibble).
  bool fahrenheit = (d[10] & B10_FAHRENHEIT) != 0;
  uint8_t tenths = fields > 15 ? d[15] : 0;
  s.indoor = fields > 11 ? temperature(d[11], tenths & 0x0F, fahrenheit) : NAN;
  s.outdoor = fields > 12 ? temperature(d[12], tenths >> 4, fahrenheit) : NAN;

  // StatusData.cpp:62-72: the first preset found in this order wins.
  if (d[9] & B9_ECO_REPORTED) s.preset = MP_ECO;
  else if ((d[8] & B8_TURBO) || (d[10] & B10_TURBO)) s.preset = MP_TURBO;
  else if (d[10] & B10_SLEEP) s.preset = MP_SLEEP;
  else if (fields > 21 && (d[21] & B21_FREEZE)) s.preset = MP_FREEZE_PROTECTION;
  else s.preset = MP_NONE;

  memcpy(s.raw, d + 1, sizeof(s.raw));
#ifdef MSB_TELEMETRY
  // msmart-ng command.py, StateResponse: error code payload[16], filter alert payload[13] & 0x20, display on
  // payload[14] != 0x70, Follow-Me payload[8] & 0x80, target humidity payload[19] & 0x7F. The MRCOOL's captured status
  // (measured on an MRCOOL unit, 2026-12-28) has d[8]=00, d[13]=0C, d[14]=00, d[16]=00, d[19]=00.
  s.error = fields > 16 ? d[16] : -1;
  s.filterAlert = fields > 13 ? (d[13] & 0x20) != 0 : -1;
  s.display = fields > 14 ? d[14] != 0x70 : -1;
  s.followMe = (d[8] & 0x80) != 0;  // within the bytes every status holds (STATUS_MIN_DATA)
  s.targetHumidity = fields > 19 ? d[19] & 0x7F : -1;
#endif
  return true;
}

bool mideaDecodeStatus(const uint8_t *f, size_t n, ClimateState &st, uint8_t *unknown) {
  if (unknown) *unknown = 0;
  MideaStatus s;
  if (!mideaParseStatus(f, n, s)) return false;
  ClMode mode;
  // StatusData.cpp:40: power off is MODE_OFF whatever the mode bits say.
  switch (s.power ? s.mode : static_cast<uint8_t>(MM_OFF)) {
    case MM_OFF: mode = CL_OFF; break;
    case MM_AUTO: mode = CL_AUTO; break;
    case MM_COOL: mode = CL_COOL; break;
    case MM_DRY: mode = CL_DRY; break;
    case MM_HEAT: mode = CL_HEAT; break;
    case MM_FAN_ONLY: mode = CL_FAN; break;
    default: return false;
  }
  // The source defines no nearest value for a fan or swing byte outside its lists: the field keeps what st had.
  uint8_t skipped = 0;
  switch (s.fan) {
    case MIDEA_FAN_AUTO: st.fan = CF_AUTO; break;
    case MIDEA_FAN_SILENT: st.fan = CF_QUIET; break;
    case MIDEA_FAN_LOW: st.fan = CF_LOW; break;
    case MIDEA_FAN_MEDIUM: st.fan = CF_MEDIUM; break;
    case MIDEA_FAN_HIGH: st.fan = CF_HIGH; break;
    case MIDEA_FAN_TURBO: st.fan = CF_TURBO; break;
    default: skipped++; break;
  }
  switch (s.swing) {
    case MIDEA_SWING_OFF: st.swing = CS_OFF; break;
    case MIDEA_SWING_VERTICAL: st.swing = CS_VERTICAL; break;
    case MIDEA_SWING_HORIZONTAL: st.swing = CS_HORIZONTAL; break;
    case MIDEA_SWING_BOTH: st.swing = CS_BOTH; break;
    default: skipped++; break;
  }
  st.valid = true;
  st.mode = mode;
  st.target = s.target;
  st.room = s.indoor;
  st.outdoor = s.outdoor;
#ifdef MSB_TELEMETRY
  st.errorKnown = s.error >= 0;  // a status that ends before d[16] carries no error code
  st.error = st.errorKnown ? static_cast<uint8_t>(s.error) : 0;
#else
  st.error = 0;
#endif
  if (unknown) *unknown = skipped;
  return true;
}
