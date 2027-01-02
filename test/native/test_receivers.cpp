// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Differential test of the UART receivers: each protocol's receiver
// in src/ takes the frames the receiver of commit 85064ba takes. The Ref* structs below carry that commit's frame
// acceptance logic (from git show 85064ba), adapted to take bytes from the test instead of the UART. 300 seeded streams per protocol: whole, damaged and cut frames, stray bytes, a header inside a body, the
// longest frame, split over passes of loop() with pauses below and above the gap, also with bytes left waiting.
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <cmath>
#include <cstdio>
#include <functional>
#include <initializer_list>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <string>
#include <vector>

#include "acaux.h"
#include "acuart.h"
#include "bridge.h"
#include "config.h"
#include "proto/haier_frame.h"
#include "proto/midea_frame.h"
#include "proto/proto_haier.h"
#include "proto/proto_midea.h"
#include "proto/proto_tcl.h"
#include "proto/tcl_frame.h"

#include <new>

// The modules' receive counters and buffers are private; the comparison reads them.
#define private public
namespace midea {
#include "proto/proto_midea.cpp"
}
namespace tcl {
#include "proto/proto_tcl.cpp"
}
namespace haier {
#include "proto/proto_haier.cpp"
}
#undef private

// The modules the comparison reads; in the firmware the registry creates the running one.
namespace midea {
MideaProtocol instance;
}
namespace tcl {
TclProtocol instance;
}
namespace haier {
HaierProtocol instance;
}

uint32_t fake_ms = 1000;
EspStub ESP;
WiFiStub WiFi;

typedef std::vector<uint8_t> Bytes;
static Bytes fromAc;
// Called before the UART hands out a byte: the module's state after the byte before it.
static std::function<void()> probe;
bool acUartActive() { return true; }
bool acUartCanSend() { return false; }
int acUartAvailable() { return (int)fromAc.size(); }
int acUartRead() { if (probe) probe(); if (fromAc.empty()) return -1; int b = fromAc.front(); fromAc.erase(fromAc.begin()); return b; }
size_t acUartWrite(const uint8_t *, size_t n) { return n; }
void acUartFlush() {}
void bridgeForward(uint8_t) {}

static int fails = 0, checks = 0;
static void expect(bool ok, const char *what) { checks++; if (!ok) { fails++; printf("FAIL: %s\n", what); } }

// ---------------------------------------------------------------- streams
static uint32_t seed;
static uint32_t rnd(uint32_t n) {
  seed = seed * 1664525u + 1013904223u;
  return (seed >> 8) % n;
}
struct Pass {
  uint32_t wait;  // ms before the pass
  Bytes bytes;    // what waits in the UART buffer then
};
// A frame of the protocol: body bytes random, with a header of the protocol inside it where header is set, of the
// greatest length where longest is set.
typedef Bytes (*Make)(bool header, bool longest);

static std::vector<Pass> stream(Make make, uint32_t gap, const Bytes &starts) {
  Bytes s;
  for (int parts = 1 + rnd(6); parts > 0; parts--) {
    const uint32_t kind = rnd(8);
    if (kind == 4) {  // stray bytes, mostly the ones a header is made of
      for (int n = 1 + rnd(12); n > 0; n--) s.push_back(rnd(4) ? starts[rnd(starts.size())] : rnd(256));
      continue;
    }
    Bytes f = make(kind == 5 || kind == 7, kind == 6);
    if (kind == 1 || kind == 7) f[rnd(f.size())] ^= 1u << rnd(8);  // damaged
    if (kind == 2) f.resize(1 + rnd(f.size() - 1));               // cut at the end
    if (kind == 3) f.erase(f.begin(), f.begin() + 1 + rnd(f.size() - 1));  // cut at the start
    s.insert(s.end(), f.begin(), f.end());
  }
  std::vector<Pass> out;
  const uint32_t style = rnd(4);
  for (size_t at = 0; at < s.size();) {
    size_t n = style == 0 ? 1 : style == 1 ? 1 + rnd(8) : style == 2 ? 1 + rnd(48) : 1 + rnd(400);
    if (n > s.size() - at) n = s.size() - at;
    const uint32_t waits[] = {0, 1, gap / 4, gap - 1, gap, gap + 50};
    const uint32_t wait = rnd(5) ? waits[rnd(2)] : waits[rnd(6)];
    out.push_back({wait, Bytes(s.begin() + at, s.begin() + at + n)});
    at += n;
    if (!rnd(12)) out.push_back({waits[rnd(6)], Bytes()});
  }
  // Silence, then a whole frame.
  out.push_back({gap + 50, Bytes()});
  out.push_back({1, make(false, false)});
  out.push_back({gap + 50, Bytes()});
  return out;
}

// ---------------------------------------------------------------- AUX: src/acaux.cpp against 85064ba
struct AuxRecord {
  char dir;
  Bytes data;
  bool operator==(const AuxRecord &o) const { return dir == o.dir && data == o.data; }
};
struct RefAux {
  static const uint8_t START = 0xBB;
  uint8_t rx[37];
  uint8_t rxLen = 0;
  uint8_t rxNeed = 0;
  uint32_t rxStart = 0;
  bool rxActive = false;
  uint32_t frames = 0, junk = 0, timeouts = 0, crcErrors = 0;
  std::vector<AuxRecord> log;
  void record(char dir) { log.push_back({dir, Bytes(rx, rx + rxLen)}); }

  void receive(Bytes &in) {
    uint32_t now = millis();
    size_t from = 0;
    // Unlike 85064ba: a pass that comes late completes the held part with the waiting bytes where that gives a frame with
    // a good CRC. Otherwise the part is given up, as before.
    if (rxActive && now - rxStart >= cfg.packet_timeout_ms) {
      Bytes whole(rx, rx + rxLen);
      whole.insert(whole.end(), in.begin(), in.end());
      const size_t n = whole.size() >= 8 && whole[1] == 0x00 && whole[6] <= 25 ? 10 + whole[6] : 0;
      const uint16_t c = n && whole.size() >= n ? auxCrc(whole.data(), n - 2) : 0;
      if (n && whole.size() >= n && whole[n - 2] == (c >> 8) && whole[n - 1] == (c & 0xFF)) {
        from = n - rxLen;
        memcpy(rx, whole.data(), n);
        rxLen = n;
        frames++;
        record('R');
      } else {
        timeouts++;
        record('E');
      }
      rxActive = false;
    }
    for (size_t at = from; at < in.size(); at++) {
      const uint8_t b = in[at];
      if (!rxActive) {
        if (b != START) { junk++; continue; }
        rxActive = true;
        rxStart = millis();
        rxLen = 0;
        rxNeed = 8;
      }
      rx[rxLen++] = b;
      if (rxLen == 2 && b != 0x00) {
        junk += 2;
        rxActive = false;
        continue;
      }
      if (rxLen == 8) {
        uint8_t len = rx[6];
        if (len > 25) { junk += 8; rxActive = false; continue; }
        rxNeed = 10 + len;
      }
      if (rxLen >= 8 && rxLen == rxNeed) {
        rxActive = false;
        uint16_t c16 = auxCrc(rx, rxLen - 2);
        if (rx[rxLen - 2] != (c16 >> 8) || rx[rxLen - 1] != (c16 & 0xFF)) {
          crcErrors++;
          record('E');
          continue;
        }
        frames++;
        record('R');
      }
    }
  }
};

static Bytes auxFrame(bool header, bool longest) {
  const uint8_t n = longest ? 25 : header ? 8 + rnd(18) : rnd(26);
  Bytes f = {0xBB, 0x00, static_cast<uint8_t>(rnd(2) ? 0x07 : 0x01), 0x00, 0x00, 0x00, n, 0x00};
  for (uint8_t i = 0; i < n; i++) f.push_back(rnd(256));
  if (header) {
    const size_t at = 8 + rnd(n - 6);
    f[at] = 0xBB;
    f[at + 1] = 0x00;
    f[at + 6] = rnd(30);
  }
  const uint16_t c = auxCrc(f.data(), f.size());
  f.push_back(c >> 8);
  f.push_back(c & 0xFF);
  return f;
}

static void testAux() {
  memset(&cfg, 0, sizeof(cfg));
  cfg.aux_enabled = 1;
  cfg.packet_timeout_ms = 150;
  seed = 1;
  int same = 0;
  uint32_t taken = 0, dropped = 0;
  for (int i = 0; i < 300; i++) {
    const std::vector<Pass> passes = stream(auxFrame, cfg.packet_timeout_ms, {0xBB, 0x00, 0x07, 0x19});
    RefAux ref;
    auxBegin();
    auxSetListenOnly(true);
    const AcStats before = auxStats();
    bool ok = true;
    for (const Pass &p : passes) {
      fake_ms += p.wait;
      fromAc = p.bytes;
      auxLogClear();
      auxLoop();
      ref.log.clear();
      Bytes in = p.bytes;
      ref.receive(in);
      std::vector<AuxRecord> got;
      for (size_t k = 0; k < auxLogCount(); k++) {
        const AuxLogEntry &e = auxLogAt(k);
        got.push_back({e.dir, Bytes(e.data, e.data + e.len)});
      }
      const AcStats &s = auxStats();
      ok = ok && got == ref.log && s.rx_frames - before.rx_frames == ref.frames &&
           s.rx_junk_bytes - before.rx_junk_bytes == ref.junk && s.rx_timeouts - before.rx_timeouts == ref.timeouts &&
           s.rx_crc_errors - before.rx_crc_errors == ref.crcErrors;
    }
    same += ok;
    taken += ref.frames;
    dropped += ref.timeouts + ref.crcErrors;
  }
  printf("receivers aux: %d of 300 streams alike, %u frames taken, %u dropped\n", same, taken, dropped);
  expect(same == 300 && taken > 300 && dropped > 100, "aux receiver takes what 85064ba took, and a late whole frame");
}

// ---------------------------------------------------------------- Midea, TCL, Haier
// What a receiver shows after a byte: frames and junk bytes counted since the stream began, the frame that byte
// completed, and the part of a frame it holds.
struct Seen {
  uint32_t frames, junk;
  Bytes taken, held;
  bool operator==(const Seen &o) const {
    return frames == o.frames && junk == o.junk && taken == o.taken && held == o.held;
  }
};

struct RefMidea {
  uint8_t rx_[MIDEA_FRAME_MAX];
  size_t rxLen_ = 0;
  uint32_t rxMs_ = 0, junk_ = 0, frames = 0;
  std::vector<Seen> trace;

  bool receive(uint8_t b) {
    if (rxLen_ == 0 && b != MIDEA_START) {
      junk_++;
      return false;
    }
    rx_[rxLen_++] = b;
    if (rxLen_ <= MIDEA_OFS_LENGTH) return false;
    size_t total = static_cast<size_t>(rx_[MIDEA_OFS_LENGTH]) + 1;
    if (total > MIDEA_OFS_DATA + 1) {
      if (rxLen_ < total) return false;
      if (mideaFrameValid(rx_, rxLen_)) return true;
    }
    junk_ += rxLen_;
    rxLen_ = 0;
    return false;
  }
  void loop(const Bytes &in) {
    const uint32_t now = millis();
    if (rxLen_ && in.empty() && now - rxMs_ >= 100) {
      junk_ += rxLen_;
      rxLen_ = 0;
    }
    trace.clear();
    for (uint8_t b : in) {
      rxMs_ = now;
      Bytes taken;
      if (receive(b)) {
        frames++;
        taken.assign(rx_, rx_ + rxLen_);
        rxLen_ = 0;
      }
      trace.push_back(seen(taken));
    }
    if (in.empty()) trace.push_back(seen(Bytes()));
  }
  Seen seen(const Bytes &taken) const { return {frames, junk_, taken, Bytes(rx_, rx_ + rxLen_)}; }
};

struct RefTcl {
  uint8_t rx_[TCL_FRAME_MAX];
  size_t rxLen_ = 0;
  uint32_t rxMs_ = 0, junk_ = 0, frames = 0;
  std::vector<Seen> trace;

  bool receive(uint8_t b) {
    static const uint8_t HEAD[3] = {TCL_START, 0x01, 0x00};
    if (rxLen_ < sizeof(HEAD) && b != HEAD[rxLen_]) {
      junk_ += rxLen_;
      rxLen_ = 0;
      if (b != TCL_START) {
        junk_++;
        return false;
      }
    }
    rx_[rxLen_++] = b;
    if (rxLen_ <= TCL_OFS_LEN) return false;
    uint8_t len = rx_[TCL_OFS_LEN];
    if (len == TCL_LEN_STATUS_61 || len == TCL_LEN_STATUS_65 || len == TCL_LEN_STATUS_68) {
      if (rxLen_ < static_cast<size_t>(len) + TCL_HEADER + 1) return false;
      if (tclFrameValid(rx_, rxLen_)) return true;
    }
    junk_ += rxLen_;
    rxLen_ = 0;
    return false;
  }
  void loop(const Bytes &in) {
    const uint32_t now = millis();
    if (rxLen_ && in.empty() && now - rxMs_ >= 100) {
      junk_ += rxLen_;
      rxLen_ = 0;
    }
    trace.clear();
    for (uint8_t b : in) {
      rxMs_ = now;
      Bytes taken;
      if (receive(b)) {
        frames++;
        taken.assign(rx_, rx_ + rxLen_);
        rxLen_ = 0;
      }
      trace.push_back(seen(taken));
    }
    if (in.empty()) trace.push_back(seen(Bytes()));
  }
  Seen seen(const Bytes &taken) const { return {frames, junk_, taken, Bytes(rx_, rx_ + rxLen_)}; }
};

// HaierReceiver of 85064ba (src/proto/haier_frame.cpp) and the gap rule of its driver.
struct RefHaier {
  uint8_t buf_[HAIER_FRAME_MAX];
  size_t len_ = 0;
  uint8_t starts_ = 0;
  bool stuffDue_ = false, done_ = false;
  uint32_t junk_ = 0, rxMs_ = 0, frames = 0;
  std::vector<Seen> trace;

  void restart() {
    len_ = 0;
    starts_ = 0;
    stuffDue_ = false;
    done_ = false;
  }
  bool partial() const { return !done_ && (len_ || starts_); }
  void drop() {
    if (!done_) junk_ += len_ + starts_;
    restart();
  }
  size_t total() const {
    if (len_ <= HAIER_OFS_FLAGS) return 0;
    return 2 + buf_[HAIER_OFS_LEN] + 1 + ((buf_[HAIER_OFS_FLAGS] & HAIER_CRC_FLAG) ? 2 : 0);
  }
  bool finish() {
    if (haierFrameValid(buf_, len_)) {
      done_ = true;
      return true;
    }
    junk_ += len_;
    restart();
    return false;
  }
  bool push(uint8_t b) {
    if (done_) restart();
    if (len_ == 0) {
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
        if (b == HAIER_STUFF && haierCrc16(buf_ + 2, buf_[HAIER_OFS_LEN]) != 0xFF55) return false;
      } else if (b == HAIER_STUFF) {
        return t && len_ == t ? finish() : false;
      } else {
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
      if (t && len_ == t && (buf_[HAIER_OFS_FLAGS] & HAIER_CRC_FLAG)) return finish();
      stuffDue_ = true;
      return false;
    }
    return t && len_ == t ? finish() : false;
  }
  void loop(const Bytes &in) {
    const uint32_t now = millis();
    if (partial() && in.empty() && now - rxMs_ >= 300) drop();
    trace.clear();
    for (uint8_t b : in) {
      rxMs_ = now;
      Bytes taken;
      if (push(b)) {
        frames++;
        taken.assign(buf_, buf_ + len_);
      }
      trace.push_back(seen(taken));
    }
    if (in.empty()) trace.push_back(seen(Bytes()));
  }
  Seen seen(const Bytes &taken) const {
    return {frames, junk_, taken, partial() ? Bytes(buf_, buf_ + len_) : Bytes()};
  }
};

static Bytes mideaFrame(bool header, bool longest) {
  uint8_t data[245], out[MIDEA_FRAME_MAX];
  const size_t n = longest ? sizeof(data) : header ? 16 + rnd(24) : 1 + rnd(40);
  for (size_t i = 0; i < n; i++) data[i] = rnd(256);
  if (header) {
    const size_t at = rnd(n - 2);
    data[at] = MIDEA_START;
    data[at + 1] = rnd(2) ? 11 + rnd(30) : rnd(256);
  }
  const size_t len = mideaBuildFrame(out, rnd(2) ? 0x03 : 0x05, 0, data, n);
  return Bytes(out, out + len);
}

static Bytes tclFrame(bool header, bool longest) {
  static const uint8_t LENS[] = {TCL_LEN_STATUS_61, TCL_LEN_STATUS_65, TCL_LEN_STATUS_68};
  const uint8_t n = longest ? TCL_LEN_STATUS_68 : LENS[rnd(3)];
  Bytes f = {TCL_START, 0x01, 0x00, TCL_CMD_POLL, n};
  for (uint8_t i = 0; i < n; i++) f.push_back(rnd(256));
  if (header) {
    const size_t at = TCL_HEADER + rnd(n - 5);
    f[at] = TCL_START;
    f[at + 1] = 0x01;
    f[at + 2] = 0x00;
    f[at + 4] = LENS[rnd(3)];
  }
  f.push_back(tclXor(f.data(), f.size()));
  return f;
}

static Bytes haierFrame(bool header, bool longest) {
  uint8_t data[HAIER_MAX_DATA], out[HAIER_WIRE_MAX];
  const size_t n = longest ? HAIER_MAX_DATA : header ? 8 + rnd(24) : rnd(32);
  for (size_t i = 0; i < n; i++) data[i] = rnd(8) ? rnd(256) : HAIER_SEPARATOR;
  if (header) {
    const size_t at = rnd(n - 3);
    data[at] = data[at + 1] = HAIER_SEPARATOR;
    data[at + 2] = 8 + rnd(24);
  }
  const size_t len = haierBuild(rnd(256), data, n, rnd(2), out);
  return Bytes(out, out + len);
}

// The module in listen-only mode against the reference, one stream after the other.
template <class Ref, class Module, class Read>
static void differ(const char *name, Module &m, Make make, uint32_t gap, const Bytes &starts, Read read) {
  seed = 2;
  int same = 0;
  uint32_t taken = 0, junk = 0;
  for (int i = 0; i < 300; i++) {
    const std::vector<Pass> passes = stream(make, gap, starts);
    Ref ref;
    fromAc.clear();
    m.setListenOnly(true);
    m.begin();
    const Seen before = read(m, false);
    bool ok = before.held.empty();
    uint32_t frames = before.frames;
    std::vector<Seen> got;
    auto look = [&]() {
      const bool took = read(m, false).frames != frames;
      Seen s = read(m, took);
      frames = s.frames;
      s.frames -= before.frames;
      s.junk -= before.junk;
      got.push_back(s);
    };
    for (const Pass &p : passes) {
      fake_ms += p.wait;
      fromAc = p.bytes;
      got.clear();
      bool first = true;
      probe = [&]() {
        if (!first) look();
        first = false;
      };
      m.loop();
      probe = nullptr;
      look();
      ref.loop(p.bytes);
      ok = ok && got == ref.trace;
    }
    m.end();
    same += ok;
    taken += ref.frames;
    junk += ref.seen(Bytes()).junk;
  }
  printf("receivers %s: %d of 300 streams alike, %u frames taken, %u junk bytes\n", name, same, taken, junk);
  expect(same == 300 && taken > 300 && junk > 1000, name);
}

int main() {
  auxLogBegin();
  testAux();
  configDefaults(cfg);
  differ<RefMidea>("midea", midea::instance, mideaFrame, 100, {MIDEA_START, 0x0B, 0x20, 0xFF},
                   [](midea::MideaProtocol &m, bool took) {
                     return Seen{m.rxFrames_, m.junk_, took ? Bytes(m.rx_, m.rx_ + m.rx_[1] + 1) : Bytes(),
                                 Bytes(m.rx_, m.rx_ + m.rxLen_)};
                   });
  differ<RefTcl>("tcl", tcl::instance, tclFrame, 100, {TCL_START, 0x01, 0x00, TCL_LEN_STATUS_61},
                 [](tcl::TclProtocol &m, bool took) {
                   return Seen{m.rxFrames_, m.junk_, took ? Bytes(m.rx_, m.rx_ + m.rx_[4] + 6) : Bytes(),
                               Bytes(m.rx_, m.rx_ + m.rxLen_)};
                 });
  differ<RefHaier>("haier", haier::instance, haierFrame, 300, {0xFF, 0x55, 0x0A, 0x00},
                   [](haier::HaierProtocol &m, bool took) {
                     const Bytes all(m.rx_.data(), m.rx_.data() + m.rx_.size());
                     return Seen{m.rxFrames_, m.rx_.junk(), took ? all : Bytes(), m.rx_.partial() ? all : Bytes()};
                   });
  printf("receivers: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
