// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// midea_frame.h - pure frame code of the Midea UART protocol (Midea, MRCOOL, Electrolux, Carrier and other units on
// the same protocol): build, check and decode frames. No UART and no timing here; proto_midea.cpp drives the link.
//
// Protocol facts come from dudanov/MideaUART (MIT license), cited as file:line of that repository:
//   frame  AA LEN APPTYPE SYNC 00 00 00 00 PROTO TYPE data... CS            (include/Frame/Frame.h:14, 36-43)
//   LEN    = number of bytes before CS; SYNC = LEN ^ APPTYPE                (src/Frame/Frame.cpp:9-10)
//   CS     = 0 - sum of bytes LEN .. last data byte, mod 256                (src/Frame/Frame.cpp:14-20)
//   data   ends with a CRC-8 over the data bytes before it                  (include/Frame/FrameData.h:23, src/Frame/FrameData.cpp:17-40)
#pragma once
#include "protocol.h"

// Frame layout (include/Frame/Frame.h:36-43).
static const uint8_t MIDEA_START = 0xAA;
static const uint8_t MIDEA_OFS_LENGTH = 1;
static const uint8_t MIDEA_OFS_APPTYPE = 2;
static const uint8_t MIDEA_OFS_SYNC = 3;
static const uint8_t MIDEA_OFS_PROTOCOL = 8;
static const uint8_t MIDEA_OFS_TYPE = 9;
static const uint8_t MIDEA_OFS_DATA = 10;
// The length byte counts the frame without CS, so a frame is at most 255 + 1 bytes.
static const size_t MIDEA_FRAME_MAX = 256;

// Appliance type of an air conditioner (include/Appliance/ApplianceBase.h:14).
static const uint8_t MIDEA_APP_AC = 0xAC;

// Frame types (include/Appliance/ApplianceBase.h:35-41).
static const uint8_t MIDEA_T_CONTROL = 0x02;        // DEVICE_CONTROL: set status
static const uint8_t MIDEA_T_QUERY = 0x03;          // DEVICE_QUERY: get status
static const uint8_t MIDEA_T_NETWORK_NOTIFY = 0x0D; // dongle -> unit network status, every 2 minutes
static const uint8_t MIDEA_T_QUERY_NETWORK = 0x63;  // unit -> dongle network status request

// First data byte of a status reply (include/Frame/FrameData.h:21).
static const uint8_t MIDEA_ID_STATUS = 0xC0;
// First data byte of a capability request and of its reply (include/Appliance/AirConditioner/StatusData.h:161-169,
// src/Appliance/AirConditioner/AirConditioner.cpp:154).
static const uint8_t MIDEA_ID_CAPABILITIES = 0xB5;
// First data byte of the property frames and of their replies: B0 sets properties (sent as DEVICE_CONTROL), B1 queries
// them (sent as DEVICE_QUERY). Layout from msmart-ng device/AC/command.py:455-500 (requests) and 1130-1190 (replies).
static const uint8_t MIDEA_ID_PROP_SET = 0xB0;
static const uint8_t MIDEA_ID_PROP_QUERY = 0xB1;
#ifdef MSB_TELEMETRY
// First data byte of a group query's reply (msmart-ng command.py, Response.construct). The query itself is data 41 21 01
// followed by 0x40 | group (msmart-ng command.py, GetGroupDataCommand).
static const uint8_t MIDEA_ID_GROUP = 0xC1;
// The groups this firmware asks for, in the order of its rounds (reference/MIDEA_GROUPS.md).
static const uint8_t MIDEA_GROUP_COUNT = 4;
static const uint8_t MIDEA_GROUPS[MIDEA_GROUP_COUNT] = {1, 2, 5, 7};

// What the group replies carry that this firmware serves. A reply writes only the fields of its own group.
struct MideaGroupData {
  // group 1
  uint8_t compressorHz, compressorTargetHz, compressorAmps, supplyVolts;
  float coilIndoor, coilOutdoor, discharge;  // degrees C, NAN = no reading
  // group 2
  uint16_t indoorFanTargetRpm, indoorFanRpm;
  // group 5
  uint8_t humidity;  // percent, 0 = the unit has no sensor
  bool defrost;
  uint16_t outdoorFanRpm;
  // group 7
  uint16_t outdoorPowerW;
};
#endif

// Property ids. The capability reply carries the same ids with value 1 for "supported".
static const uint16_t MIDEA_PROP_SWING_ANGLE_V = 0x0009;  // midea-local devices/ac/message.py:1216-1234
static const uint16_t MIDEA_PROP_SWING_ANGLE_H = 0x000A;  // midea-local devices/ac/message.py:1216-1234
static const uint16_t MIDEA_PROP_BUZZER = 0x001A;         // msmart-ng device.py:840-841; midea-local message.py:1167-1173
static const uint16_t MIDEA_PROP_SELF_CLEAN = 0x0039;     // msmart-ng command.py:102; midea-local message.py:386
static const uint16_t MIDEA_PROP_BREEZE_AWAY = 0x0042;    // msmart-ng command.py:143
static const uint16_t MIDEA_PROP_ANION = 0x021E;          // msmart-ng command.py:83; capability only, see below
#ifdef MSB_TELEMETRY
// The further controls (midea-props-design.md 25.3, b1props-research.md), from the published sources only: none has
// been tried on a unit.
static const uint16_t MIDEA_PROP_GEAR = 0x0048;            // msmart-ng command.py:41; the power limit in percent
static const uint16_t MIDEA_PROP_FRESH_AIR = 0x004B;       // msmart-ng command.py:150-173; midea-local message.py:1206-1215
static const uint16_t MIDEA_PROP_JET_COOL = 0x0067;        // msmart-ng command.py:49
static const uint16_t MIDEA_PROP_OUTDOOR_SILENT = 0x00CD;  // msmart-ng command.py:156; on is the advertised value
static const uint16_t MIDEA_PROP_IECO = 0x00E3;            // msmart-ng command.py:154-176
// The longest value written: iECO's 13 bytes. The data of one property frame, with its message id and CRC-8, fits the
// 25 bytes of a queued request.
static const size_t MIDEA_PROP_VALUE_MAX = 13;
static const size_t MIDEA_PROP_DATA_MAX = 25;
#endif
// A reply entry with this bit in its result byte was refused (msmart-ng command.py:1130-1190; 0x11 seen in
// test_command.py:997-1017).
static const uint8_t MIDEA_PROP_REFUSED = 0x10;

#ifdef MSB_TELEMETRY
// One property to set: len bytes of value.
struct MideaProp {
  uint16_t id;
  uint8_t len;
  uint8_t value[MIDEA_PROP_VALUE_MAX];
};
#else
// One property to set; every property written here has a value of one byte.
struct MideaProp {
  uint16_t id;
  uint8_t value;
};
#endif
// One entry of a B0 / B1 reply.
struct MideaPropEntry {
  uint16_t id;
  uint8_t result;  // MIDEA_PROP_REFUSED bit: refused
  uint8_t len;     // number of value bytes, may be 0
  uint8_t value;   // the first value byte, 0 when len is 0
#ifdef MSB_TELEMETRY
  uint8_t value2;  // the second value byte, 0 when len is below 2
#endif
};

// The lowest and highest set point of one mode, degrees C.
struct MideaRange {
  float min;
  float max;
};

// What this firmware reads from the unit's capability reply.
struct MideaCaps {
  bool temperatures;  // the reply carried the set point limits below
  MideaRange cool;    // limits as reported, one pair for each of the three modes the source keeps them for
  MideaRange autom;   // (include/Appliance/AirConditioner/Capabilities.h:96-101); autom = auto mode
  MideaRange heat;
  bool activeClean;   // the unit reports the self clean function
  bool breezeAway;    // and these: breeze away, the ionizer (anion), the two swing angles
  bool anion;
  bool swingAngleV;
  bool swingAngleH;
#ifdef MSB_TELEMETRY
  bool filterReminder;  // the unit reports the filter reminder, and a target humidity that can be set
  bool targetHumidity;
  bool freshAir;          // the further controls of 25.3
  bool jetCool;
  uint8_t outdoorSilent;  // the value that switches it on, 0 = the unit has none
  bool ieco;              // the reply names cool, heat or both
  bool iecoCool;
  bool iecoHeat;
  uint8_t gear;           // the capability's value: 1 = the levels 75 and 50, 2 and 3 = 80 to 1; 0 = none
#endif
};

// Raw mode values of status data byte 2, bits 5..7 (include/Appliance/AirConditioner/StatusData.h:10-23).
enum MideaMode : uint8_t { MM_OFF = 0, MM_AUTO = 1, MM_COOL = 2, MM_DRY = 3, MM_HEAT = 4, MM_FAN_ONLY = 5 };

// Raw fan values of status data byte 3 (StatusData.h:26-39).
static const uint8_t MIDEA_FAN_AUTO = 102;
static const uint8_t MIDEA_FAN_SILENT = 20;
static const uint8_t MIDEA_FAN_LOW = 40;
static const uint8_t MIDEA_FAN_MEDIUM = 60;
static const uint8_t MIDEA_FAN_HIGH = 80;
static const uint8_t MIDEA_FAN_TURBO = 100;

// Raw swing values of status data byte 7, bits 0..3 (StatusData.h:42-51).
static const uint8_t MIDEA_SWING_OFF = 0x0;
static const uint8_t MIDEA_SWING_BOTH = 0xF;
static const uint8_t MIDEA_SWING_VERTICAL = 0xC;
static const uint8_t MIDEA_SWING_HORIZONTAL = 0x3;

// Presets; one at a time (StatusData.h:54-65, src/Appliance/AirConditioner/StatusData.cpp:74-97).
enum MideaPreset : uint8_t { MP_NONE = 0, MP_SLEEP = 1, MP_TURBO = 2, MP_ECO = 3, MP_FREEZE_PROTECTION = 4 };

// The unit's Fahrenheit display: data byte 10, bit 2 (include/Appliance/AirConditioner/StatusData.h:115-116,
// isFahrenheits / setFahrenheits). Data byte 10 is MideaStatus::raw[9] and MideaSet::status[9].
static const uint8_t MIDEA_RAW_FAHRENHEIT_AT = 9;
static const uint8_t MIDEA_RAW_FAHRENHEIT_BIT = 0x04;

// The ionizer: data byte 9, bit 5, so MideaStatus::raw[8] and MideaSet::status[8] (msmart-ng command.py:406-407 and
// 1085; midea-local devices/ac/message.py:1081 and 1484). Source only, until the hardware test.
static const uint8_t MIDEA_RAW_ANION_AT = 8;
static const uint8_t MIDEA_RAW_ANION_BIT = 0x20;

// Raw fields of a status reply (data starting with C0).
struct MideaStatus {
  bool power;
  uint8_t mode;     // MideaMode as reported (bits 5..7 of byte 2), also when power is off
  float target;     // degrees C
  uint8_t fan;      // raw fan byte, 30 and 50 already turned into 40 and 60
  uint8_t swing;    // raw swing nibble
  float indoor;     // degrees C, NAN if the reply does not have it
  float outdoor;    // degrees C, NAN if the reply does not have it
  uint8_t preset;   // MideaPreset
  uint8_t raw[10];  // data bytes 1..10, the part a set frame starts from (StatusData.h:75)
#ifdef MSB_TELEMETRY
  // Further fields of the status (msmart-ng command.py, StateResponse); -1 = the data does not reach the byte.
  int16_t error;           // error code, 0 = none
  int8_t filterAlert;      // 0 / 1
  int8_t display;          // 0 / 1, the unit's display
  int8_t followMe;         // 0 / 1
  int16_t targetHumidity;  // percent
#endif
};

// Everything a set frame (DEVICE_CONTROL, data 40 ...) carries.
struct MideaSet {
  uint8_t status[10];  // data bytes 1..10 of the last status reply (MideaStatus::raw)
  uint8_t mode;        // MideaMode; MM_OFF switches the unit off
  float target;        // degrees C; NAN leaves the temperature bytes as in status
  int16_t fan;         // raw fan byte; -1 leaves it
  int16_t swing;       // raw swing nibble; -1 leaves it
  uint8_t preset;      // MideaPreset
  bool beeper;         // the unit beeps on this command
  uint8_t proto;       // protocol byte to send: the one of the last frame received from the unit
};

// CRC-8 of the data part (src/Frame/FrameData.cpp:17-40).
uint8_t mideaCrc8(const uint8_t *d, size_t n);

// A complete frame: start byte, length rule and checksum (the receiver's checks, src/Appliance/ApplianceBase.cpp:30-48).
bool mideaFrameValid(const uint8_t *f, size_t n);

// Wrap data (which already ends with its CRC-8) into a frame of the given type; returns the frame length, 0 if the
// data does not fit into one frame. out must hold MIDEA_OFS_DATA + n + 1 bytes.
size_t mideaBuildFrame(uint8_t *out, uint8_t type, uint8_t proto, const uint8_t *data, size_t n);

// Status query frame (34 bytes) with message id msgId. proto is the protocol byte; 0 before the unit has sent a frame
// (src/Appliance/ApplianceBase.cpp:70, ApplianceBase.h:140).
size_t mideaBuildQuery(uint8_t *out, uint8_t msgId, uint8_t proto = 0);

// Capability request (sent as DEVICE_QUERY): the first one (15 bytes), or with second the follow-up (16 bytes) that
// asks for the rest when a reply says there is more.
size_t mideaBuildCapabilityQuery(uint8_t *out, bool second, uint8_t proto = 0);

// Read a capability reply (a valid frame whose data starts with B5); false for any other frame. Only what the reply
// carries is written into caps, so the two replies of one exchange add up in the same object. more receives whether
// the unit has further records for the follow-up request.
bool mideaParseCapabilities(const uint8_t *f, size_t n, MideaCaps &caps, bool &more);

// Property set frame, data B0 count {id-low id-high length value} msgId CRC-8 (msmart-ng command.py:455-500; the same
// bytes were sent to the unit in the MRCOOL capture 2026-12-27). 0 if the properties do not fit: without MSB_TELEMETRY
// more than 5, else when 2 + the sum of (3 + len) + 2 is above MIDEA_PROP_DATA_MAX.
size_t mideaBuildPropertySet(uint8_t *out, uint8_t msgId, uint8_t proto, const MideaProp *p, size_t n);

// Property query frame for one id, data B1 01 id-low id-high msgId CRC-8 (msmart-ng command.py:455-500). One id per
// frame: a unit answers with an empty list when one id of a query is not supported (midea-local message.py:773-781).
size_t mideaBuildPropertyQuery(uint8_t *out, uint8_t msgId, uint8_t proto, uint16_t id);

#ifdef MSB_TELEMETRY
// Group query frame (33 bytes, sent as DEVICE_QUERY): data 41 21 01 (0x40 | group), sixteen 00, msgId, CRC-8. Only for
// a group of MIDEA_GROUPS, else 0: other frames that begin with 41 change the unit (msmart-ng command.py, the display
// and Follow-Me commands), so no other bytes are built here.
size_t mideaBuildGroupQuery(uint8_t *out, uint8_t msgId, uint8_t proto, uint8_t group);

// Read the reply to the query for group: a valid frame of type 0x03 whose data starts with C1, names that group in the
// low nibble of data byte 3, holds every byte read before its message id and ends in a CRC-8 or a 2's-complement sum of
// the data before it (msmart-ng command.py, Response.validate). False for any other frame; out is then left as it was.
bool mideaParseGroupReply(const uint8_t *f, size_t n, uint8_t group, MideaGroupData &out);
#endif

// Read a property reply: a valid frame whose data starts with B0 or B1 (returned in kind), holds count entries of
// id(2) result length value, then the message id and a CRC-8 that matches (msmart-ng command.py:1130-1190). At most
// max entries go to out; count receives how many did. An entry that does not fit into the data ends the walk.
bool mideaParsePropertyReply(const uint8_t *f, size_t n, MideaPropEntry *out, size_t max, size_t &count,
                             uint8_t &kind);

// Set frame (36 bytes) built from the last status and the wanted fields.
size_t mideaBuildSet(const MideaSet &s, uint8_t *out);

// Network status frame (32 bytes): the answer to a 0x63 request (type MIDEA_T_QUERY_NETWORK) and the periodic notify
// (type MIDEA_T_NETWORK_NOTIFY). signal is 0..4 (mideaSignalLevel), ip is the address in its usual order a.b.c.d.
size_t mideaBuildNetwork(uint8_t *out, uint8_t type, uint8_t proto, bool connected, uint8_t signal,
                         const uint8_t ip[4]);

// WiFi RSSI in dBm -> the signal level 1..4 of the network frame (src/Appliance/ApplianceBase.cpp:122-131).
uint8_t mideaSignalLevel(int32_t dbm);

// Raw fields of a valid frame whose data starts with C0 and holds bytes 0..10, the message id and the check byte; false
// for any other frame.
bool mideaParseStatus(const uint8_t *f, size_t n, MideaStatus &s);

// Neutral state of a valid frame whose data starts with C0. False for any other frame and for a mode outside the
// source's list; st is then left as it was. A fan or swing value outside the source's lists leaves that field of st as
// it was; unknown, when given, receives the number of such fields. st.ms is not written: the caller stamps it.
bool mideaDecodeStatus(const uint8_t *f, size_t n, ClimateState &st, uint8_t *unknown = nullptr);
