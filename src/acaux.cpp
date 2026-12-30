// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// acaux.cpp - AUX protocol engine: framing, CRC, ping replies, status polling, decoding, commands.
// Every rule here is taken from reference/AUX_SPEC.md (which cites GrKoR aux_ac.h / AUX_HVAC_Protocol).
#include "acaux.h"
#include <stddef.h>
#include <new>
#include <umm_malloc/umm_heap_select.h>
#include "acuart.h"
#include "bridge.h"
#include "config.h"

// ---------------------------------------------------------------- constants (AUX_SPEC.md 1, 2, 3)
static const uint8_t START = 0xBB;
static const uint8_t T_PING = 0x01, T_CMD = 0x06, T_INFO = 0x07;
static const uint8_t C_SET = 0x01, C_SMALL = 0x11, C_BIG = 0x21, C_PERIODIC = 0x2C;
static const uint8_t MAX_FRAME = 35;              // 8 + 25 + 2
static const uint32_t LINK_TIMEOUT_MS = 10000;

// ---------------------------------------------------------------- state
static AcState st;
static AcStats stats;
static bool running = false;
static bool paused = false;
static bool listenOnly = false;
static bool hasPing = false;
static uint32_t lastPingMs = 0;
static uint32_t lastPollMs = 0;
static bool pollNow = false;

// receive
static uint8_t rx[MAX_FRAME + 2];
static uint8_t rxLen = 0;
static uint8_t rxNeed = 0;
static uint32_t rxStart = 0;
static bool rxActive = false;

// transmit
static bool pingDue = false;
static uint8_t seqFrame[MAX_FRAME];
static uint8_t seqFrameLen = 0;     // >0: a sequence frame waits to be sent
static uint8_t rawFrame[MAX_FRAME];
static uint8_t rawFrameLen = 0;

// sequence
enum Step : uint8_t { S_NONE = 0, S_SMALL, S_BIG, S_SET };
static Step seq[4];
static uint8_t seqCount = 0, seqPos = 0;
static bool waiting = false;       // request sent, waiting for its reply
static bool sentPending = false;   // request queued, not yet on the wire
static uint32_t waitStart = 0;
static uint8_t setCrc[2];
static bool seqIsCommand = false;

// Commands not yet sent, oldest first. They are applied one after another to the body of the set frame, so a newer
// command always acts on the result of the older ones (applyCommand's rules clear what it replaces).
static AcCommand *queue = nullptr;  // AUX_QUEUE_MAX entries (auxQueueBegin); queueLen is 0 while there is none
static uint8_t queueLen = 0;
static uint32_t failed = 0;       // auxFailedKeys()
static uint32_t replaced = 0;     // auxReplacedKeys()
static uint32_t sentKeys = 0;     // the settings of the set frame that is not acknowledged yet
static uint16_t queuedSeq = 0;    // the oldest number in the queue, 0 = none
static uint16_t wireSeq = 0;      // the oldest number in the running command sequence
// Body of the set frame of the running command sequence; it stands for the unit's state until that sequence ends.
static uint8_t sentBody[15];
static bool sentValid = false;

// The queued self clean: its outcome so far, and whether the set frame waiting to be sent asks for it.
static CleanSend cleanSend = CSEND_NONE;
static bool cleanInFrame = false;

// log
static const size_t LOG_N = AUX_LOG_ENTRIES;
static AuxLogEntry *logBuf = nullptr;  // LOG_N entries (auxLogBegin)
static_assert(sizeof(AuxLogEntry) % 4 == 0 && alignof(AuxLogEntry) == 4, "a log entry is copied in words");

// The log may be in IRAM, which takes 32 bit loads and stores: volatile keeps the compiler from making a byte copy.
typedef uint32_t __attribute__((__may_alias__)) LogWord;
static void copyEntry(void *to, const void *from) {
  volatile LogWord *t = static_cast<volatile LogWord *>(to);
  const volatile LogWord *f = static_cast<const volatile LogWord *>(from);
  for (size_t i = 0; i < sizeof(AuxLogEntry) / 4; i++) t[i] = f[i];
}
static size_t logHead = 0, logCount = 0;

// ---------------------------------------------------------------- helpers
uint16_t auxCrc(const uint8_t *data, size_t len) {
  // AUX_SPEC.md 1.4: big-endian 16-bit word sum, odd length padded with 0x00, one end-around fold,
  // invert, & 0xFFFF. Sent high byte first.
  uint32_t crc = 0;
  for (size_t i = 0; i < len; i += 2) {
    uint16_t hi = data[i];
    uint16_t lo = (i + 1 < len) ? data[i + 1] : 0;
    crc += (hi << 8) + lo;
  }
  crc = (crc >> 16) + (crc & 0xFFFF);
  crc = ~crc;
  return crc & 0xFFFF;
}

void auxLogBegin() {
  if (logBuf) return;
  HeapSelectIram iram;  // tls_budget.h, LOG_BLOCK
  logBuf = new (std::nothrow) AuxLogEntry[LOG_N];
}

void auxLogRelease() {
  delete[] logBuf;
  logBuf = nullptr;
  logHead = logCount = 0;
}

void auxLogRaw(char dir, const uint8_t *data, size_t len) {
  if (!logBuf) return;
  AuxLogEntry e = {};
  e.ms = millis();
  e.dir = dir;
  e.len = len > sizeof(e.data) ? sizeof(e.data) : len;
  if (e.len) memcpy(e.data, data, e.len);
  copyEntry(&logBuf[logHead], &e);
  logHead = (logHead + 1) % LOG_N;
  if (logCount < LOG_N) logCount++;
}

size_t auxLogCount() { return logCount; }
AuxLogEntry auxLogAt(size_t i) {
  AuxLogEntry e;
  copyEntry(&e, &logBuf[(logHead + LOG_N - logCount + i) % LOG_N]);
  return e;
}
void auxLogClear() { logHead = logCount = 0; }

const char *modeName(uint8_t m) {
  switch (m) {
    case MODE_AUTO: return "auto";
    case MODE_COOL: return "cool";
    case MODE_DRY: return "dry";
    case MODE_HEAT: return "heat";
    case MODE_FAN: return "fan_only";
    default: return "unknown";
  }
}

const char *fanName(uint8_t f) {
  switch (f) {
    case FAN_HIGH: return "high";
    case FAN_MEDIUM: return "medium";
    case FAN_LOW: return "low";
    case FAN_AUTO: return "auto";
    default: return "unknown";
  }
}

// Build a frame (header + body + CRC) into out; returns its length.
static uint8_t buildFrame(uint8_t *out, uint8_t type, uint8_t pingFlag, const uint8_t *body, uint8_t len) {
  out[0] = START;
  out[1] = 0x00;
  out[2] = type;
  out[3] = 0x80;  // from the dongle (AUX_SPEC.md 1.1)
  out[4] = pingFlag;
  out[5] = 0x00;
  out[6] = len;
  out[7] = 0x00;
  memcpy(out + 8, body, len);
  uint16_t c = auxCrc(out, 8 + len);
  out[8 + len] = c >> 8;
  out[9 + len] = c & 0xFF;
  return 10 + len;
}

size_t auxSmallStatusRequest(uint8_t *out, size_t max) {
  static const uint8_t body[2] = {C_SMALL, 0x01};  // AUX_SPEC.md 3.1
  if (max < sizeof(body) + 10) return 0;           // 8 header bytes and 2 CRC bytes around the body
  return buildFrame(out, T_CMD, 0x00, body, sizeof(body));
}

static void transmit(const uint8_t *f, uint8_t len, char dir) {
  acUartWrite(f, len);
  acUartFlush();
  stats.tx_frames++;
  auxLogRaw(dir, f, len);
}

// ---------------------------------------------------------------- decode (AUX_SPEC.md 3.3, 3.4)
static void fillSmall(AcState &st, const uint8_t *b) {  // b = small-status or set-frame body, 15 bytes
  st.vlouver = b[2] & 0x07;
  st.setpoint = 8 + (b[2] >> 3) + b[14] / 10.0f;
  st.hlouver = b[3] & 0xE0;
  st.fan = b[5] & 0xE0;
  st.turbo = b[6] & 0x40;
  st.mute = b[6] & 0x80;
  st.mode = b[7] & 0xE0;
  st.fahrenheit = b[7] & 0x02;
  st.sleep = b[7] & 0x04;
  st.power = b[10] & 0x20;
  st.health = b[10] & 0x02;
  st.health_status = b[10] & 0x01;
  st.clean = b[10] & 0x04;
  st.display = ((b[12] & 0x10) != 0) != (cfg.display_inverted != 0);
  st.mildew = b[12] & 0x08;
  st.powlim_on = b[13] & 0x80;
  st.powlim_val = b[13] & 0x7F;
}

static void decodeSmall(const uint8_t *b) {  // b = body, 15 bytes
  memcpy(st.small_body, b, 15);
  fillSmall(st, b);
  st.small_valid = true;
  st.small_ms = millis();
}

static void decodeBig(const uint8_t *b, uint8_t len) {  // b = body, 24 or 25 bytes
  memcpy(st.big_body, b, len);
  st.big_len = len;
  st.inverter = b[2] & 0x20;
  st.defrost = b[4] & 0x20;
  st.real_fan = b[5] & 0x07;
  st.ambient = (int)b[7] - 0x20 + (b[23] & 0x0F) / 10.0f;
  st.t_inbound = (int)b[9] - 0x20;
  st.t_outdoor = (int)b[12] - 0x20;
  st.t_outbound = (int)b[13] - 0x20;
  st.t_compressor = (int)b[14] - 0x20;
  st.inverter_power = b[16];
  st.error_byte = b[21];
  st.big_valid = true;
  st.big_ms = millis();
}

// ---------------------------------------------------------------- command build (AUX_SPEC.md 4)
static void applyCommand(uint8_t *b, const AcCommand &c) {
  // b = a copy of the last small-status body; body[0..1] become 01 01.
  b[0] = 0x01;
  b[1] = C_SET;
  uint8_t mode = b[7] & 0xE0;
  if (c.mode >= 0) {
    mode = c.mode & 0xE0;
    b[7] = (b[7] & ~0xE0) | mode;
    if (c.power < 0) b[10] |= 0x20;  // choosing a mode switches the unit on (aux.h:2994-3055)
    if (mode == MODE_DRY) { b[6] &= ~0x40; b[7] &= ~0x04; }  // DRY: turbo off, sleep off
    if (mode == MODE_FAN) b[7] &= ~0x04;                     // FAN: sleep off
  }
  if (c.power >= 0) b[10] = c.power ? (b[10] | 0x20) : (b[10] & ~0x20);
  if (!isnan(c.setpoint) && mode != MODE_FAN) {
    float t = c.setpoint;
    if (t < 16) t = 16;
    if (t > 32) t = 32;
    uint8_t ti = (uint8_t)t;
    b[2] = (b[2] & 0x07) | ((ti - 8) << 3);
    if (t - ti >= 0.5f) b[4] |= 0x80; else b[4] &= ~0x80;
    b[14] = ((uint16_t)(t * 10)) % 10;
  }
  if (c.fan >= 0) {
    b[5] = (b[5] & ~0xE0) | (c.fan & 0xE0);
    b[6] &= ~0xC0;  // a fan speed clears turbo and mute (aux.h:3071-3101)
  }
  if (c.turbo >= 0) {
    if (c.turbo) { b[6] |= 0x40; b[6] &= ~0x80; } else b[6] &= ~0x40;
  }
  if (c.mute >= 0) {
    if (c.mute) { b[6] |= 0x80; b[6] &= ~0x40; } else b[6] &= ~0x80;
  }
  if (c.sleep >= 0) {
    b[7] = c.sleep ? (b[7] | 0x04) : (b[7] & ~0x04);
    if (c.sleep) b[10] &= ~0x03;  // sleep clears health and health status (aux.h:3144-3166)
  }
  if (c.fahrenheit >= 0) b[7] = c.fahrenheit ? (b[7] | 0x02) : (b[7] & ~0x02);
  if (c.vlouver >= 0) b[2] = (b[2] & ~0x07) | (c.vlouver & 0x07);
  if (c.hswing >= 0) b[3] = (b[3] & ~0xE0) | (c.hswing ? 0x00 : (cfg.hlouver_off_value & 0xE0));
  if (c.health >= 0) {
    b[10] = c.health ? (b[10] | 0x02) : (b[10] & ~0x02);
    if (c.health) { b[6] &= ~0xC0; b[7] &= ~0x04; }  // health clears turbo, mute, sleep (aux.h:3204-3234)
  }
  if (c.clean >= 0) {
    b[10] = c.clean ? (b[10] | 0x04) : (b[10] & ~0x04);
    if (c.clean) b[12] &= ~0x08;  // clean clears mildew (aux.h:3189-3202)
  }
  if (c.mildew >= 0) {
    b[12] = c.mildew ? (b[12] | 0x08) : (b[12] & ~0x08);
    if (c.mildew) b[10] &= ~0x04;  // mildew clears clean (aux.h:3236-3253)
  }
  if (c.display >= 0) {
    bool bit = (c.display != 0) != (cfg.display_inverted != 0);
    b[12] = bit ? (b[12] | 0x10) : (b[12] & ~0x10);
  }
  if (c.powlim_on >= 0) b[13] = c.powlim_on ? (b[13] | 0x80) : (b[13] & ~0x80);
  if (c.powlim_val >= 0) {
    int v = c.powlim_val;
    if (v < 30) v = 30;
    if (v > 100) v = 100;
    b[13] = (b[13] & 0x80) | (v & 0x7F);
  }
  // CLEAN goes out only with power off (AUX_SPEC.md 4.4). The bit can come from an earlier queued command or from the
  // status of a unit that is cleaning; a frame that leaves the unit on must not carry it.
  if (b[10] & 0x20) b[10] &= ~0x04;
}

// A queued command put on the freshly read status. The power state can differ from the one the command was judged
// against (the remote, or a set frame that failed), so the two conditions that depend on it are checked again: self
// clean only with the unit off, health only with it on (AUX_SPEC.md 4.4). A part that no longer fits is left out.
// Returns the settings of c that the frame does not carry.
static uint32_t replayCommand(uint8_t *body, AcCommand c) {
  uint8_t after[15];
  memcpy(after, body, 15);
  applyCommand(after, c);
  const bool powerAfter = after[10] & 0x20;
  uint32_t left = 0;
  if (!isnan(c.setpoint) && (after[7] & 0xE0) == MODE_FAN) left |= keyBit(AK_TARGET);  // applyCommand() ignores it
  // With "Unit holds its own temperature in AUTO" on (proto_aux.cpp, targetFixed()) none goes into the frame in auto.
  // The setting counts as it is now, when the frame is built.
  if (!isnan(c.setpoint) && (after[7] & 0xE0) == MODE_AUTO && auxAutoOwn(cfg)) {
    c.setpoint = NAN;
    left |= keyBit(AK_TARGET);
  }
  if (c.clean == 1 && powerAfter) { c.clean = -1; left |= keyBit(AK_CLEAN); }
  if (c.health == 1 && !powerAfter) { c.health = -1; left |= keyBit(AK_HEALTH); }
  applyCommand(body, c);
  return left;
}

// ---------------------------------------------------------------- settings by name
// The settings a command names. There is no power setting on this unit: power is the mode (proto/protocol.h).
static uint32_t keysOf(const AcCommand &c) {
  static const struct {
    uint8_t at, key;  // the int8_t field of AcCommand, the ApiKey
  } FLAGS[] = {
#define FLAG(field, key) {offsetof(AcCommand, field), key}
      FLAG(turbo, AK_TURBO),   FLAG(mute, AK_MUTE),       FLAG(sleep, AK_SLEEP),     FLAG(fahrenheit, AK_FAHRENHEIT),
      FLAG(hswing, AK_SWING),  FLAG(health, AK_HEALTH),   FLAG(clean, AK_CLEAN),     FLAG(display, AK_DISPLAY),
      FLAG(mildew, AK_MILDEW), FLAG(powlim_on, AK_POWER_LIMIT)};
#undef FLAG
  uint32_t k = 0;
  for (const auto &f : FLAGS)
    if (reinterpret_cast<const int8_t *>(&c)[f.at] >= 0) k |= 1u << f.key;
  if (c.byFan) k = (k & ~(1u << c.byFan)) | keyBit(AK_FAN);
  k |= c.swKeys;
  if (c.power >= 0 || c.mode >= 0) k |= keyBit(AK_MODE);
  if (!isnan(c.setpoint)) k |= keyBit(AK_TARGET);
  if (c.fan >= 0) k |= keyBit(AK_FAN);
  if (c.bySwing) k |= keyBit(AK_SWING);
  else if (c.vlouver >= 0) k |= keyBit(AK_VERTICAL_LOUVER);
  if (c.powlim_val >= 0) k |= keyBit(AK_POWER_LIMIT_VALUE);
  return k;
}
static uint32_t queuedKeys() {
  uint32_t k = 0;
  for (uint8_t i = 0; i < queueLen; i++) k |= keysOf(queue[i]);
  return k;
}
// The queue is not going to be sent.
static void dropQueue() {
  failed |= queuedKeys();
  queueLen = 0;
  queuedSeq = 0;
}

uint32_t auxFailedKeys() { return failed; }
uint32_t auxReplacedKeys() { return replaced & failed; }
void auxNumbered(uint16_t seq) {
  if (queueLen && !queuedSeq) queuedSeq = seq;
}
uint16_t auxUnfinished() {
  return olderSeq(queueLen ? queuedSeq : 0, seqCount && seqIsCommand ? wireSeq : 0);
}

// ---------------------------------------------------------------- queue
// The pending self clean is not going to be sent; why says so.
static void dropClean(CleanSend why) {
  if (cleanSend == CSEND_PENDING) cleanSend = why;
  cleanInFrame = false;
}

CleanSend auxCleanOutcome() { return cleanSend; }
bool auxBusy() { return queueLen || (seqCount && seqIsCommand); }

// The body as it will be once everything sent and queued has taken effect: the running sequence's set body, else the
// last reported one, with the queued commands applied in order.
static void pendingBody(uint8_t *b) {
  memcpy(b, sentValid ? sentBody : st.small_body, 15);
  for (uint8_t i = 0; i < queueLen; i++) applyCommand(b, queue[i]);
}

// Whether the mode bits of pendingBody() are the unit's or a command's, and not those of the zeroed body before the
// first status, which read as auto (MODE_AUTO is 0).
static bool modeKnown(const AcCommand &c) {
  if (st.small_valid || sentValid || c.mode >= 0) return true;
  for (uint8_t i = 0; i < queueLen; i++)
    if (queue[i].mode >= 0) return true;
  return false;
}

const AcState &auxPendingState() {
  static AcState pending;
  pending = st;
  if (sentValid || queueLen) {
    uint8_t b[15];
    pendingBody(b);
    fillSmall(pending, b);
    pending.small_valid = true;
  }
  return pending;
}

bool auxQueueCommand(const AcCommand &in, String &err) {
  AcCommand c = in;
  c.setpoint = setPointStep(c.setpoint, true);
  if (c.mode >= 0 && c.mode != MODE_AUTO && c.mode != MODE_COOL && c.mode != MODE_DRY && c.mode != MODE_HEAT &&
      c.mode != MODE_FAN) { err = F("bad mode"); return false; }
  if (c.fan >= 0 && c.fan != FAN_HIGH && c.fan != FAN_MEDIUM && c.fan != FAN_LOW && c.fan != FAN_AUTO) {
    err = F("bad fan"); return false;
  }
  if (c.vlouver >= 0 && (c.vlouver > 7 || c.vlouver == 6)) { err = F("bad vertical louver"); return false; }
  if (!isnan(c.setpoint) && (c.setpoint < 16 || c.setpoint > 32)) { err = F("setpoint outside 16..32"); return false; }
  if (!cfg.aux_enabled) { err = F("AUX engine disabled"); return false; }
  // Conditions the GrKoR component enforces (AUX_SPEC.md 4.4), judged on the state after this command and the
  // ones before it.
  uint8_t after[15];
  pendingBody(after);
  applyCommand(after, c);
  bool powerAfter = after[10] & 0x20;
  // applyCommand() leaves the set temperature alone in fan mode, so it is refused and not reported as queued.
  if (!isnan(c.setpoint) && (after[7] & 0xE0) == MODE_FAN) { err = F("no set temperature in fan mode"); return false; }
  // With "Unit holds its own temperature in AUTO" on (proto_aux.cpp, targetFixed()) none is taken for an AUX unit in
  // auto. While the mode is not known the command is queued, and replayCommand() judges it on the status that is read.
  // An off unit keeps its mode bits; nothing was measured about one, so its text speaks of the stored mode only.
  if (!isnan(c.setpoint) && modeKnown(c) && (after[7] & 0xE0) == MODE_AUTO && auxAutoOwn(cfg)) {
    if (powerAfter) err = F("no set temperature is sent in auto mode");
    else err = F("no set temperature while the stored mode is auto: name another mode");
    return false;
  }
  if (c.clean == 1 && powerAfter) { err = F("self clean only while the unit is off"); return false; }
  if (c.health == 1 && !powerAfter) { err = F("health only while the unit is on"); return false; }
  if ((c.powlim_on >= 0 || c.powlim_val >= 0) && !(st.big_valid && st.inverter)) {
    err = F("power limit only on inverter units"); return false;
  }
  // Nothing may be sent now, so the command is refused and not held for later (the other modules do the same).
  if (paused) { err = F("TCP bridge connected"); return false; }
  if (listenOnly) { err = F("listen only"); return false; }
  if (!acUartCanSend()) {
    err = acUartActive() ? F("no TX pin") : F("AC UART not open");
    return false;
  }
  if (!queue) { err = F("AUX engine not running"); return false; }
  if (queueLen >= AUX_QUEUE_MAX) { err = F("command queue full"); return false; }
  queue[queueLen++] = c;
  failed &= ~keysOf(c);
  replaced &= ~keysOf(c);
  if (c.clean == 1) cleanSend = CSEND_PENDING;
  return true;
}

// ---------------------------------------------------------------- sequences
static void startSeq(const Step *steps, uint8_t n, bool isCmd) {
  memcpy(seq, steps, n * sizeof(Step));
  seqCount = n;
  seqPos = 0;
  waiting = false;
  sentPending = false;
  seqIsCommand = isCmd;
  wireSeq = 0;
}

static void abortSeq(bool timeout) {
  if (seqCount && timeout) {
    if (seqIsCommand) stats.cmd_failed++; else stats.poll_timeouts++;
    auxLogRaw('E', nullptr, 0);
  }
  // AC did not answer the first request of a command sequence: drop the command instead of retrying forever.
  if (seqCount && seqIsCommand && seqPos == 0) {
    dropQueue();
    dropClean(CSEND_NO_REPLY);
  }
  // A set frame that was not acknowledged: its settings failed, but for those a newer queued command holds.
  failed |= sentKeys & ~queuedKeys();
  sentKeys = 0;
  if (cleanInFrame) dropClean(CSEND_NO_LINK);  // the set frame that asked for it is discarded unsent
  sentValid = false;
  seqCount = seqPos = 0;
  waiting = sentPending = false;
  seqFrameLen = 0;
}

// The switches that a later command can turn off, and their bit in the set body.
static const struct {
  int8_t AcCommand::*field;
  uint8_t key, at, bit;
} ENDED[] = {{&AcCommand::turbo, AK_TURBO, 6, 0x40}, {&AcCommand::mute, AK_MUTE, 6, 0x80},
             {&AcCommand::sleep, AK_SLEEP, 7, 0x04}, {&AcCommand::health, AK_HEALTH, 10, 0x02},
             {&AcCommand::mildew, AK_MILDEW, 12, 0x08}};
// The fan setting a set body gives the unit: the turbo and mute flags where one is set, else the speed.
static uint16_t fanSetting(const uint8_t *b) { return b[6] & 0xC0 ? (b[6] & 0xC0) << 8 : b[5] & 0xE0; }

static void prepareStep() {
  uint8_t body[15];
  switch (seq[seqPos]) {
    case S_SMALL:
      seqFrameLen = auxSmallStatusRequest(seqFrame, sizeof(seqFrame));
      break;
    case S_BIG:
      body[0] = C_BIG; body[1] = 0x01;
      seqFrameLen = buildFrame(seqFrame, T_CMD, 0x00, body, 2);
      break;
    case S_SET: {
      if (!st.small_valid) { abortSeq(true); return; }
      memcpy(body, st.small_body, 15);
      bool wantsClean = false;
      // The clean bit a queued command set was cleared by a later one; a user's command, not only the schedule's,
      // asked for it; what the newest queued command asks of it (-1 none).
      bool cleanEnded = false, userClean = false;
      int8_t askClean = -1;
      uint32_t left = 0;
      sentKeys = 0;
      uint32_t on = 0;    // the switches whose own key asked for "on" last
      uint32_t gone = 0;  // the settings a later command or field turned off or overwrote
      // What the newest command of the fan, the two swing directions and the louver asked for; 0 / -1 = none.
      uint16_t askFan = 0;
      int8_t askV = -1, askH = -1, askL = -1;
      for (uint8_t i = 0; i < queueLen; i++) {
        const AcCommand &c = queue[i];
        const uint32_t k = keysOf(c);  // a flag that came as a fan speed is not under its own key
        if (c.clean == 1) {
          wantsClean = true;
          if (!c.scheduled) userClean = true;
        }
        if (c.clean >= 0) askClean = c.clean;
        const bool hadClean = body[10] & 0x04;
        const uint32_t out = replayCommand(body, c);
        if (hadClean && !(body[10] & 0x04) && c.clean != 0) cleanEnded = true;
        const uint32_t in = k & ~out;
        for (const auto &e : ENDED) {
          const int8_t v = c.*e.field;
          if (v == 0) on &= ~(1u << e.key);
          else if (v > 0) on |= in & (1u << e.key);  // a fan speed's flag is not in k: an earlier switch "on" stays
        }
        // AK_TURBO and AK_MUTE are 5 and 6, so this is the flag's bit as fanSetting() has it.
        if (k & keyBit(AK_FAN)) askFan = c.byFan ? 0x200 << c.byFan : c.fan & 0xE0;
        if (c.hswing >= 0) askH = c.hswing;
        if (c.vlouver >= 0 && c.bySwing) askV = c.vlouver == 0;
        if (k & keyBit(AK_VERTICAL_LOUVER)) askL = c.vlouver;
        left = (left & ~in) | out;  // a later command that carries the setting makes up for an earlier one
        gone = (gone & ~in) | c.lost;
        sentKeys |= in;
      }
      for (const auto &e : ENDED)
        if (!(body[e.at] & e.bit)) gone |= on & (1u << e.key);
      static_assert(AK_TURBO == 5 && AK_MUTE == 6, "keys beside the frame bits");
      if (askFan && askFan != fanSetting(body)) gone |= keyBit(AK_FAN);
      if ((askV >= 0 && askV != !(body[2] & 0x07)) || (askH >= 0 && askH != !(body[3] & 0xE0))) gone |= keyBit(AK_SWING);
      if (askL >= 0 && askL != (body[2] & 0x07)) gone |= keyBit(AK_VERTICAL_LOUVER);
      // A set temperature taken in another mode, with a later command that leaves the unit in fan mode, or in auto
      // while the unit holds its own there: the frame may carry it, and the unit does not use it.
      const uint8_t lastMode = body[7] & 0xE0;
      if ((lastMode == MODE_AUTO && auxAutoOwn(cfg)) || lastMode == MODE_FAN) gone |= sentKeys & keyBit(AK_TARGET);
      queueLen = 0;
      wireSeq = queuedSeq;
      queuedSeq = 0;
      cleanInFrame = wantsClean && (body[10] & 0x04);
      // A clean the newest command took back (clean off) is what the frame carries.
      if (wantsClean && !cleanInFrame && askClean != 0) {
        left |= keyBit(AK_CLEAN);
        if (cleanEnded && userClean) gone |= keyBit(AK_CLEAN);  // a later command took its place
      }
      left |= gone;
      failed |= left;
      replaced |= gone;
      sentKeys &= ~left;
      // Running: the unit itself reports power on. Otherwise a queued command (a power on) took the clean's place.
      if (wantsClean && !cleanInFrame) dropClean(st.small_body[10] & 0x20 ? CSEND_RUNNING : CSEND_REPLACED);
      memcpy(sentBody, body, 15);
      sentValid = true;
      seqFrameLen = buildFrame(seqFrame, T_CMD, 0x00, body, 15);
      setCrc[0] = seqFrame[23];
      setCrc[1] = seqFrame[24];
      break;
    }
    default:
      abortSeq(false);
      return;
  }
  sentPending = true;
}

static void stepDone() {
  waiting = false;
  seqPos++;
  if (seqPos >= seqCount) {
    if (seqIsCommand) stats.cmd_ok++; else stats.poll_ok++;
    seqCount = seqPos = 0;
    sentValid = false;
  }
}

static void runSequencer() {
  uint32_t now = millis();
  if (waiting && now - waitStart >= cfg.reply_timeout_ms) abortSeq(true);
  if (seqCount == 0) {
    // Nothing is sent before the AC's first ping (aux.h:1379).
    if (!hasPing || paused || listenOnly || !acUartCanSend()) return;
    if (queueLen) {
      static const Step s[] = {S_SMALL, S_SET, S_SMALL};
      startSeq(s, 3, true);
    } else if (pollNow || now - lastPollMs >= cfg.poll_ms) {
      static const Step s[] = {S_SMALL, S_BIG};
      startSeq(s, 2, false);
      lastPollMs = now;
      pollNow = false;
    } else {
      return;
    }
  }
  if (!waiting && !sentPending) prepareStep();
}

// ---------------------------------------------------------------- receive
static void handleFrame() {
  uint8_t len = rx[6];
  const uint8_t *body = rx + 8;
  stats.rx_frames++;
  auxLogRaw('R', rx, rxLen);
  if (rx[2] == T_PING) {
    if (len != 0) return;  // a ping with a body is rejected (aux.h:1367-1375)
    stats.pings++;
    hasPing = true;
    lastPingMs = millis();
    if (cfg.ping_reply && !paused && !listenOnly && acUartCanSend()) pingDue = true;
    return;
  }
  if (rx[2] != T_INFO || len < 2 || body[0] != 0x01) return;  // replies carry body[0] = 0x01 (AUX_SPEC.md 3.2)
  uint8_t code = body[1];
  if (code == C_SMALL && len == 0x0F) {
    decodeSmall(body);
    if (waiting && seq[seqPos] == S_SMALL) stepDone();
  } else if ((code == C_BIG || code == C_PERIODIC) && (len == 0x18 || len == 0x19)) {
    decodeBig(body, len);
    if (code == C_BIG && waiting && seq[seqPos] == S_BIG) stepDone();
  } else if (code == C_SET && len == 0x04) {
    if (waiting && seq[seqPos] == S_SET) {
      if (body[2] == setCrc[0] && body[3] == setCrc[1]) {
        sentKeys = 0;  // acknowledged
        stepDone();
      }
      else abortSeq(true);
    }
  }
}

static void receive() {
  uint32_t now = millis();
  if (rxActive && now - rxStart >= cfg.packet_timeout_ms) {
    stats.rx_timeouts++;
    auxLogRaw('E', rx, rxLen);
    rxActive = false;
  }
  while (acUartAvailable() > 0) {
    int c = acUartRead();
    if (c < 0) break;
    uint8_t b = (uint8_t)c;
    bridgeForward(b);
    if (!rxActive) {
      if (b != START) { stats.rx_junk_bytes++; continue; }
      rxActive = true;
      rxStart = millis();
      rxLen = 0;
      rxNeed = 8;
    }
    rx[rxLen++] = b;
    if (rxLen == 2 && b != 0x00) {  // header byte 1 is always 0x00 (AUX_SPEC.md 1.1)
      stats.rx_junk_bytes += 2;
      rxActive = false;
      continue;
    }
    if (rxLen == 8) {
      uint8_t len = rx[6];
      if (len > 25) { stats.rx_junk_bytes += 8; rxActive = false; continue; }
      rxNeed = 10 + len;
    }
    if (rxLen >= 8 && rxLen == rxNeed) {
      rxActive = false;
      uint16_t c16 = auxCrc(rx, rxLen - 2);
      if (rx[rxLen - 2] != (c16 >> 8) || rx[rxLen - 1] != (c16 & 0xFF)) {
        stats.rx_crc_errors++;
        auxLogRaw('E', rx, rxLen);
        continue;
      }
      handleFrame();
    }
  }
}

// ---------------------------------------------------------------- transmit (only while the RX side is idle)
static void sendPending() {
  if (paused || listenOnly || !acUartCanSend()) return;
  if (rxActive || acUartAvailable() > 0) return;  // aux.h:1237-1246: send only with an empty RX FIFO
  if (pingDue) {
    static const uint8_t pingBody[8] = {0x1C, 0x27, 0, 0, 0, 0, 0, 0};  // AUX_SPEC.md 2.2
    uint8_t f[18];
    uint8_t n = buildFrame(f, T_PING, 0x01, pingBody, 8);
    transmit(f, n, 'T');
    pingDue = false;
    return;
  }
  if (rawFrameLen) {
    transmit(rawFrame, rawFrameLen, 'T');
    rawFrameLen = 0;
    return;
  }
  if (sentPending && seqFrameLen) {
    transmit(seqFrame, seqFrameLen, 'T');
    if (cleanInFrame) {
      cleanSend = CSEND_SENT;
      cleanInFrame = false;
    }
    seqFrameLen = 0;
    sentPending = false;
    waiting = true;
    waitStart = millis();
  }
}

// ---------------------------------------------------------------- public
bool auxQueueBegin() {
  if (!queue) queue = new (std::nothrow) AcCommand[AUX_QUEUE_MAX];
  return queue != nullptr;
}

void auxQueueRelease() {
  dropQueue();
  delete[] queue;
  queue = nullptr;
}

void auxBegin() {
  auxQueueBegin();
  memset(&st, 0, sizeof(st));
  running = cfg.aux_enabled != 0;
  hasPing = false;
  abortSeq(false);
  queueLen = 0;  // a command queued while another protocol ran must not reach the unit later
  queuedSeq = 0;
  failed = replaced = 0;
  cleanSend = CSEND_NONE;
  cleanInFrame = false;
  rxActive = false;
  pingDue = false;
  rawFrameLen = 0;
  lastPollMs = millis();
}

void auxStop() {
  running = false;
  dropClean(CSEND_NO_LINK);
  dropQueue();
  abortSeq(false);
  pingDue = false;
  rawFrameLen = 0;
}

// The pings stopped for LINK_TIMEOUT_MS. hasPing is cleared, so that the old ping time cannot read as a live link
// when millis() wraps; nothing is polled until the next ping, and what was queued is dropped instead of being sent
// whenever the unit returns. A command dropped that way is counted as failed and marked in the frame log.
static void expireLink() {
  if (!hasPing || millis() - lastPingMs < LINK_TIMEOUT_MS) return;
  hasPing = false;
  if (queueLen || (seqCount && seqIsCommand)) {
    stats.cmd_failed++;
    auxLogRaw('E', nullptr, 0);
  }
  dropQueue();
  dropClean(CSEND_NO_LINK);
  abortSeq(false);
  pingDue = false;
}

void auxLoop() {
  if (!acUartActive()) return;
  expireLink();
  receive();
  if (!running) {
    // AUX engine disabled: bytes still reach the bridge through receive(); nothing is sent.
    pingDue = false;
    return;
  }
  runSequencer();
  sendPending();
}

bool auxLinkUp() { return hasPing && millis() - lastPingMs < LINK_TIMEOUT_MS; }
uint32_t auxLastPingMs() { return lastPingMs; }
const AcState &auxState() { return st; }
const AcStats &auxStats() { return stats; }
void auxRequestPoll() { pollNow = true; }

bool auxSendRaw(const uint8_t *body, uint8_t len, uint8_t type) {
  if (paused || listenOnly || !acUartCanSend()) return false;
  if (len > 25) len = 25;
  rawFrameLen = buildFrame(rawFrame, type, 0x00, body, len);
  return true;
}

// Sending stops (TCP bridge, listen only): nothing that waits may go out later, at another time of day. Queued
// commands, a raw frame and the running sequence are dropped; a queued self clean reports CSEND_SILENCED.
static void silence() {
  dropQueue();
  rawFrameLen = 0;
  dropClean(CSEND_SILENCED);
  abortSeq(false);
  pingDue = false;
}

void auxSetPaused(bool p) {
  if (p && !paused) silence();
  paused = p;
}

void auxSetListenOnly(bool on) {
  if (on) silence();
  listenOnly = on;
}
