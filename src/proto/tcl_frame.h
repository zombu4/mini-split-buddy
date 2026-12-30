// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// tcl_frame.h - pure frame code of the TCL UART protocol: build, check and decode frames. No UART and no timing
// here; proto_tcl.cpp drives the link.
//
// Protocol facts, cited as file:line of these sources (facts only, no code taken over):
//   TCLAC  I-am-nightingale/tclac (no licence), components/tclac/
//   PROTO  Kannix2005/esphome-tcl-ac (MIT license), PROTOCOL.md, with its recordings under captures/
//   ACH    adaasch/AC-hack, Readme.md
//   CODES  kralonur/tcl-ac-original-module-esphome, firmware/components/tcl_ac/ac_report.h: one author's reading of
//          one version of the original Wi-Fi module's firmware
//
// Frame on the wire (PROTO:30-35, ACH:37-41):
//   BB d1 d2 CMD LEN payload[LEN] XOR
//   d1 d2  = 00 01 from the dongle to the unit, 01 00 from the unit to the dongle
//   XOR    = exclusive or of all bytes before it (PROTO:272, TCLAC tclac.cpp:716-722)
// "Byte n" below counts from the BB start byte.
#pragma once
#include "protocol.h"

static const uint8_t TCL_START = 0xBB;
static const size_t TCL_OFS_CMD = 3;
static const size_t TCL_OFS_LEN = 4;
static const size_t TCL_HEADER = 5;                 // start, direction, command, length

// Commands (PROTO:51-52, TCLAC tclac.cpp:606). The unit answers both with a status frame.
static const uint8_t TCL_CMD_SET = 0x03;
static const uint8_t TCL_CMD_POLL = 0x04;

// Payload lengths of the unit's status frames (TCLAC tclac.cpp:93-101); the frame is 6 bytes longer.
static const uint8_t TCL_LEN_STATUS_61 = 0x37;
static const uint8_t TCL_LEN_STATUS_65 = 0x3B;
static const uint8_t TCL_LEN_STATUS_68 = 0x3E;
static const size_t TCL_FRAME_MAX = 68;

static const size_t TCL_QUERY_LEN = 8;              // the status query
static const size_t TCL_SET_LEN = 38;               // the set frame (TCLAC tclac.h:119-120)

// Set point range in C, whole degrees (TCLAC climate.py:31-33). The lower end is also the owner's minimum.
static const int TCL_TARGET_MIN = 16;
static const int TCL_TARGET_MAX = 31;

// The settings a status frame reports and a set frame carries.
struct TclSettings {
  bool power;
  // ClMode other than CL_OFF; -1 = a mode value outside the sources' list. The mode value is 0 while the unit is off:
  // Kannix2005/esphome-tcl-ac PROTOCOL.md:195 (the whole byte, frame byte 7, after a set with power off), and the 72
  // status frames with the power bit clear in that project's captures all hold byte 7 = 0x00.
  int8_t mode;
  int8_t target;    // degrees C
  uint8_t fanStep;  // the status fan step 0..7: 0 auto, 1 low, 4 middle, 2 medium, 5 high, 3 focus (PROTO:117-127)
  bool quiet, turbo;
  bool health, comfort, eco, display, sleep;
  bool swingV, swingH;
  uint8_t vaneV;    // louver setting: bits 3..4 swing range, bits 0..2 fixed position (PROTO:129-136)
  uint8_t vaneH;    // louver setting: bits 3..5 swing range, bits 0..2 fixed position
  bool beeper;      // set frames only: the unit beeps on the frame (PROTO:100); no status carries it
};

// The fixed position and swing range fields of the two louver bytes (PROTO:132-135).
static const uint8_t TCL_VANE_POSITION = 0x07;
static const uint8_t TCL_VANE_V_RANGE = 0x18;
static const uint8_t TCL_VANE_H_RANGE = 0x38;
static const uint8_t TCL_VANE_RANGE_SHIFT = 3;

// Exclusive or of n bytes.
uint8_t tclXor(const uint8_t *d, size_t n);

// A complete frame from the unit: start and direction bytes BB 01 00, a status length, total = LEN + 6 and the XOR.
bool tclFrameValid(const uint8_t *f, size_t n);

// The status query BB 00 01 04 02 01 00 BD (TCLAC tclac.h:124, ACH:108); returns TCL_QUERY_LEN.
size_t tclBuildQuery(uint8_t *out);

// The set frame for the wanted settings; returns TCL_SET_LEN. An off unit gets no mode, fan or function bits
// except the louver and swing settings (TCLAC tclac.cpp:351-364).
size_t tclBuildSet(const TclSettings &s, uint8_t *out);

// Settings and temperatures of a valid status frame (command 03 or 04); false for any other frame. room and
// outdoor are degrees C. codes, where given, gets the frame's code flags as UnitCodes::bits holds them (protocol.h);
// flags in bytes the frame does not carry are clear.
bool tclParseStatus(const uint8_t *f, size_t n, TclSettings &s, float &room, float &outdoor
#ifdef MSB_TELEMETRY
                    , uint8_t *codes = nullptr
#endif
);

// Neutral state of parsed settings. False when the unit is on in a mode outside the list; st then keeps its mode.
// A fan step outside the list leaves st.fan as it was. st.valid follows the return value; st.ms is not written.
bool tclDecodeStatus(const TclSettings &s, float room, float outdoor, ClimateState &st);
