// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// acaux.h - AUX air-conditioner UART protocol engine (spec: reference/AUX_SPEC.md).
// Frame: BB 00 TYPE WIFI X 00 LEN 00 | body[LEN] | CRC16 hi lo.
#pragma once
#include <Arduino.h>
#include "proto/protocol.h"  // CleanSend

// Values as they appear on the wire (AUX_SPEC.md 3.3).
enum AcMode : uint8_t { MODE_AUTO = 0x00, MODE_COOL = 0x20, MODE_DRY = 0x40, MODE_HEAT = 0x80, MODE_FAN = 0xC0 };
enum AcFan : uint8_t { FAN_HIGH = 0x20, FAN_MEDIUM = 0x40, FAN_LOW = 0x60, FAN_AUTO = 0xA0 };

struct AcState {
  // small status (07 `01 1x`)
  bool small_valid;
  uint32_t small_ms;
  bool power;
  uint8_t mode;        // AcMode
  float setpoint;      // degrees C
  uint8_t fan;         // AcFan
  bool turbo, mute, sleep, fahrenheit;
  uint8_t vlouver;     // 0 swing, 1..5 positions, 7 stopped
  uint8_t hlouver;     // raw bits 5-7: 0x00 swing, 0x20/0xE0 off
  bool health, health_status, clean, display, mildew;
  bool powlim_on;
  uint8_t powlim_val;  // percent
  uint8_t small_body[15];

  // big status (07 `01 2x`)
  bool big_valid;
  bool big_expired;       // older than auxStatusMaxAge(): stays so until the next one, whatever millis() reads then
  uint32_t big_ms;
  bool inverter;
  float ambient;
  int8_t t_inbound, t_outdoor, t_outbound, t_compressor;
  uint8_t inverter_power; // percent
  uint8_t real_fan;       // 0 off, 1 mute/clean, 2 low, 4 mid, 6 high, 7 turbo
  bool defrost;
  uint8_t error_byte;     // big-status packet byte 29 (README: 0x07 while E5 is shown)
  uint8_t big_len;
  uint8_t big_body[25];
};

// The oldest a status may be and still stand for the unit: 12000 ms, three query periods of the factory module, or three of a longer poll_ms, so that a slower poll does not leave the
// status old most of the time.
inline uint32_t auxStatusMaxAge(uint32_t pollMs) { return pollMs > 4000 ? 3 * pollMs : 12000; }

// Whether what the big status carries is still current: it is no older than auxStatusMaxAge(). big_expired (set by
// auxLoop() in acaux.cpp) keeps an old one old when millis() wraps.
inline bool auxBigFresh(const AcState &s, uint32_t now, uint32_t pollMs) {
  return s.big_valid && !s.big_expired && now - s.big_ms <= auxStatusMaxAge(pollMs);
}

// A change request; fields left at their "untouched" value are not changed.
struct AcCommand {
  int8_t power = -1;          // 0/1
  int16_t mode = -1;          // AcMode
  float setpoint = NAN;
  int16_t fan = -1;           // AcFan
  int8_t turbo = -1, mute = -1, sleep = -1, fahrenheit = -1;
  int8_t vlouver = -1;        // 0..5, 7
  int8_t hswing = -1;         // 1 swing, 0 off
  bool bySwing = false;       // hswing and vlouver came as the neutral swing: that is the setting a failure names
  uint8_t byFan = 0;          // ApiKey of the flag, turbo or mute, that came as a fan speed: its failure names "fan"
  uint8_t swKeys = 0;         // keyBit()s named beside byFan or bySwing: turbo, mute, vertical_louver
  uint32_t lost = 0;          // keyBit()s of fields that a later field of the same command overwrote
  int8_t health = -1, clean = -1, display = -1, mildew = -1;
  int8_t powlim_on = -1;
  int16_t powlim_val = -1;    // 30..100
  bool scheduled = false;     // the self clean schedule's own command: its clean is not listed as replaced
};

struct AcStats {
  uint32_t rx_frames, rx_crc_errors, rx_timeouts, rx_junk_bytes, tx_frames;
  uint32_t pings, poll_ok, poll_timeouts, cmd_ok, cmd_failed;
};

// The commands the queue holds (the heap model counts its block, proto/proto_aux.cpp).
const uint8_t AUX_QUEUE_MAX = 16;

void auxBegin();
// The command queue, on the heap: auxBegin() allocates it too. auxQueueRelease() drops what waits; without a queue no
// command is taken.
bool auxQueueBegin();
void auxQueueRelease();
void auxLoop();
void auxStop();                    // stop sending (OTA, settings change); parser keeps running when UART is open
bool auxLinkUp();                  // a ping arrived in the last 10 s
uint32_t auxLastPingMs();
const AcState &auxState();
const AcStats &auxStats();
bool auxBusy();                    // a command is queued, or the one sent is not confirmed yet
// The settings (keyBit, proto/protocol.h) of commands that were taken and then not sent or not acknowledged. A bit is
// cleared when a newer command for that setting is taken, and all of them by auxBegin().
uint32_t auxFailedKeys();
uint32_t auxReplacedKeys();  // those of them that a later command turned off or overwrote
// The command just queued has the number seq; auxUnfinished() is the oldest number not finished, 0 = none.
void auxNumbered(uint16_t seq);
uint16_t auxUnfinished();
// Queue a change; queued commands take effect in the order given.
bool auxQueueCommand(const AcCommand &cmd, String &err);
// What became of the queued clean = 1 command: pending until its set frame is on the wire or is not going to be.
CleanSend auxCleanOutcome();
// auxState() with everything sent but not yet confirmed and everything queued applied to it.
const AcState &auxPendingState();
// Whether the last small status is no older than auxStatusMaxAge(cfg.poll_ms): else it does not stand for the unit.
bool auxStatusFresh();
// The dongle's Wi-Fi state, given every loop. Going up queues 0B 00 02 and 0B 00 03, going down after that 0B 00 01.
void auxSetNetworkUp(bool up);
// Builds header + CRC (test packets); false, and nothing kept, while nothing may or can be sent.
bool auxSendRaw(const uint8_t *body, uint8_t len, uint8_t type);
void auxSetPaused(bool paused);    // bridge client connected: no transmissions at all
void auxSetListenOnly(bool on);  // protocol detection: parse only, transmit nothing (no ping replies, no polls)
uint16_t auxCrc(const uint8_t *data, size_t len);
// The read-only 20 01 query (the factory module's periodic one), written into out; returns its length, 0 if max is too
// small.
size_t auxProbeRequest(uint8_t *out, size_t max);

// Frame log (newest last).
struct AuxLogEntry {
  uint32_t ms;
  char dir;      // 'R' received, 'T' sent, 'B' bridge raw TX, 'E' error
  uint8_t len;
  uint8_t data[35];
};
// The log is on the heap, in the signed 4 MB build on the second one (IRAM): setup() allocates it once, a firmware update
// releases it (main.cpp). While there is none, auxLogRaw() records nothing and auxLogCount() is 0. Entries are copied
// into and out of it in whole 32 bit words.
const size_t AUX_LOG_ENTRIES = 48;
void auxLogBegin();
void auxLogRelease();
size_t auxLogCount();
AuxLogEntry auxLogAt(size_t i);  // a copy; 0 = oldest
void auxLogClear();
void auxLogRaw(char dir, const uint8_t *data, size_t len);

const char *modeName(uint8_t m);
const char *fanName(uint8_t f);
