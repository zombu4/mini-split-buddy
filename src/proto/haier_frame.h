// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// haier_frame.h - pure frame code of the Haier UART protocol, both command sets (smartAir2 and hOn): build, unstuff,
// check and receive frames, decode status data and write control data. No UART and no timing here; proto_haier.cpp
// drives the link.
//
// Protocol facts, cited as file:line of these two sources:
//   HP    paveldn/HaierProtocol (MIT license), paths below its src/
//   ESPH  the haier component of ESPHome, paths below esphome/components/haier/
//
// Frame on the wire (HP transport/haier_frame.cpp:77-92, 336-371):
//   FF FF LEN FLAGS 00 00 00 00 00 TYPE data... CS [CRC high, CRC low]
//   LEN    = 8 + number of data bytes (transport/haier_frame.cpp:84)
//   FLAGS  = 0x40 when a CRC follows the checksum, else 0 (transport/haier_frame.cpp:8, 86)
//   CS     = 8-bit sum of LEN .. last data byte, plus 0x55 for every FF among them (transport/haier_frame.cpp:116-140)
//   CRC    = CRC-16/ARC of LEN .. last data byte (transport/haier_frame.cpp:14-66, 116-137)
//   every FF after the two start bytes is followed by 55 (transport/haier_frame.cpp:336-368)
// A "logical" frame below is the frame with those 55 bytes taken out.
#pragma once
#include "protocol.h"

static const uint8_t HAIER_SEPARATOR = 0xFF;  // start byte, sent twice (transport/haier_frame.h:12)
static const uint8_t HAIER_STUFF = 0x55;      // follows every FF of the body (transport/haier_frame.h:13)
static const uint8_t HAIER_CRC_FLAG = 0x40;   // FLAGS bit: a CRC follows (transport/haier_frame.cpp:8)

// Offsets in a logical frame (transport/haier_frame.cpp:9-11).
static const size_t HAIER_OFS_LEN = 2;
static const size_t HAIER_OFS_FLAGS = 3;
static const size_t HAIER_OFS_TYPE = 9;
static const size_t HAIER_OFS_DATA = 10;

static const size_t HAIER_MIN_LEN = 8;                                  // LEN .. TYPE (transport/haier_frame.h:15)
static const size_t HAIER_MAX_LEN = 0xF1;                               // transport/haier_frame.h:10
static const size_t HAIER_MAX_DATA = HAIER_MAX_LEN - HAIER_MIN_LEN;
static const size_t HAIER_FRAME_MAX = 2 + HAIER_MAX_LEN + 3;            // logical: start, LEN bytes, CS, CRC
static const size_t HAIER_WIRE_MAX = 2 + 2 * (HAIER_MAX_LEN + 3);       // every byte after the start stuffed
static const size_t HAIER_PROBE_LEN = 13;                               // the status query without CRC

// Frame types (HP protocol/haier_frame_types.h:15-35).
static const uint8_t HAIER_T_CONTROL = 0x01;       // read or set parameters
static const uint8_t HAIER_T_STATUS = 0x02;        // the answer to a control frame
static const uint8_t HAIER_T_INVALID = 0x03;       // the unit could not handle the request
static const uint8_t HAIER_T_ALARM = 0x04;         // alarm report sent by the unit
static const uint8_t HAIER_T_CONFIRM = 0x05;       // acknowledgment
static const uint8_t HAIER_T_VERSION = 0x61;       // device version request
static const uint8_t HAIER_T_VERSION_RESP = 0x62;
static const uint8_t HAIER_T_DEVICE_ID = 0x70;     // device id request
static const uint8_t HAIER_T_DEVICE_ID_RESP = 0x71;

// Control data sizes. smartAir2: the 24 bytes of HaierPacketControl (ESPH smartair2_packet.h:9-77). hOn: 10 bytes
// (ESPH climate.py:40 PROTOCOL_CONTROL_PACKET_SIZE, hon_packet.h:62-111).
static const size_t HAIER_SMARTAIR2_CTL = 24;
static const size_t HAIER_HON_CTL = 10;
static const size_t HAIER_CTL_MAX = HAIER_SMARTAIR2_CTL;

// The settings and readings of a status reply, and the settings a control frame is to reach.
struct HaierSettings {
  bool power;
  int8_t mode;   // ClMode other than CL_OFF, -1 = a mode byte outside the source's list
  int8_t fan;    // CF_AUTO .. CF_HIGH, -1 = outside the list
  int8_t swing;  // ClSwing
  float target;  // degrees C
  bool turbo, quiet, sleep, health;
  bool tenC;                   // 10 C heat setting (ESPH smartair2_packet.h:56, hon_packet.h:76)
  bool selfClean, steriClean;  // hOn: a cleaning cycle is running
  float room;                  // degrees C
  float outdoor;               // degrees C, NAN if not reported
  uint8_t error;
  bool display;     // the unit's display is on (ESPH smartair2_climate.cpp:382, hon_climate.cpp:802)
  bool beeper;      // control frames only: the unit beeps (hOn, ESPH hon_climate.cpp:801)
  bool fahrenheit;  // hOn: Fahrenheit instead of Celsius (ESPH hon_packet.h:81)
  bool lockRemote;  // hOn: the unit's remote control is disabled (ESPH hon_packet.h:91)
  uint8_t vaneV;    // hOn: vertical airflow byte value, 0C / 0E while swinging (ESPH hon_packet.h:7-17); else 0
  uint8_t vaneH;    // hOn: horizontal airflow value, 7 while swinging (ESPH hon_packet.h:20-27); else 0
};

// Last vane positions that were not "swinging"; hOn needs a position to switch a swing off.
struct HaierVanes {
  uint8_t vertical;
  uint8_t horizontal;
};
// Centre positions, the source's values before any was seen (ESPH hon_climate.cpp:645, hon_packet.h:12, 21).
static const uint8_t HAIER_VANE_V_CENTER = 0x06;
static const uint8_t HAIER_VANE_H_CENTER = 0x00;

// CRC-16/ARC; a block can be summed in parts by passing the result of the part before as crc.
uint16_t haierCrc16(const uint8_t *d, size_t n, uint16_t crc = 0);

// Build the wire bytes of a frame; returns their count, 0 if the data does not fit into a frame. out must hold
// HAIER_WIRE_MAX bytes, or 2 + 2 * (n + 11) for a shorter data block.
size_t haierBuild(uint8_t type, const uint8_t *data, size_t n, bool crc, uint8_t *out);

// Take the 55 after every FF out of bytes that follow the FF FF start. Returns the new length (out must hold n
// bytes), -1 if an FF is not followed by 55.
int haierUnstuff(const uint8_t *in, size_t n, uint8_t *out);

// A logical frame: start bytes, length, checksum and, if flagged, CRC.
bool haierFrameValid(const uint8_t *f, size_t n);

// Byte-wise receiver: turns wire bytes into valid logical frames.
class HaierReceiver {
 public:
  // true when data() / size() hold a valid frame; it stays until the next push.
  bool push(uint8_t b);
  const uint8_t *data() const { return buf_; }
  size_t size() const { return len_; }
  bool partial() const { return !done_ && (len_ || starts_); }  // inside a frame
  void drop();                                                  // give up the frame under way
  uint32_t junk() const { return junk_; }                       // bytes that were not part of a valid frame

 private:
  void restart();
  size_t total() const;  // length of the logical frame under way, 0 while FLAGS is still missing
  bool finish();

  uint8_t buf_[HAIER_FRAME_MAX];
  size_t len_ = 0;
  uint8_t starts_ = 0;     // FF bytes seen in front of a LEN byte, at most 2
  bool stuffDue_ = false;  // the last byte stored is an FF of the body
  bool done_ = false;
  uint32_t junk_ = 0;
};

// Decode the data of a status frame (subcommand, then control and, for hOn, sensor bytes). false if the size is not
// that of the command set. ctl receives the control bytes (HAIER_CTL_MAX large). A mode or fan byte outside the
// source's list gives -1. s.outdoor is filled whenever the byte is above 0.
bool haierDecodeStatus(bool hon, const uint8_t *data, size_t n, HaierSettings &s, uint8_t *ctl, HaierVanes &vanes);

// Write into control bytes (a copy of the last status') what differs between have and want, plus the bits the
// command set requires in every control frame.
void haierEncodeControl(bool hon, const HaierSettings &have, const HaierSettings &want, const HaierVanes &vanes,
                        uint8_t *ctl);

// hOn: turn a copy of the last status' control bytes into the group-parameters frame that starts a self clean
// (ESPH hon_climate.cpp:1586-1602). smartAir2 has no such command in the sources.
void haierEncodeSelfClean(uint8_t *ctl);
