// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of src/proto/haier_frame.cpp and src/proto/proto_haier.cpp.
//
// Expected bytes come from two places, neither of them the code under test:
//   - paveldn/HaierProtocol (MIT license), test/simple_transport_test/test.cpp: the status query with CRC (:85), the
//     stuffed frame (:174), a status captured from a hOn unit (TEST 9) and the FF-in-CRC cases (TEST 10-18)
//   - an independent Python oracle kept outside this repository (python3 oracle.py) that applies the frame rules of
//     src/transport/haier_frame.cpp and the layouts of ESPHome's smartair2_packet.h and hon_packet.h
// Build and run: sh test/native/run.sh
#include "acuart.h"
#include "api_core.h"
#include "config.h"
#include "proto/haier_frame.h"
#include "proto/proto_haier.h"
#include "pairs.h"
#include "tpl_dump.h"
#include <vector>

// The registry creates one module at a time; this file tests one and keeps it.
static AcProtocol &haierProtocol() {
  static AcProtocol *module = haierModule.create();
  return *module;
}

uint32_t fake_ms = 1000;
EspStub ESP;
Config cfg;

// ---- UART stub: a byte queue from the "unit" and a capture of what the module sends.
static std::vector<uint8_t> fromAc, sent;
bool acUartActive() { return true; }
static bool canSend = true;  // false: a receive-only wiring
bool acUartCanSend() { return canSend; }
int acUartAvailable() { return (int)fromAc.size(); }
int acUartRead() { if (fromAc.empty()) return -1; int b = fromAc.front(); fromAc.erase(fromAc.begin()); return b; }
size_t acUartWrite(const uint8_t *b, size_t n) { sent.insert(sent.end(), b, b + n); return n; }
void bridgeForward(uint8_t) {}  // no TCP bridge client here; test_detect.cpp covers the bridge

static int fails = 0, checks = 0;
static void expect(bool ok, const char *what) { checks++; if (!ok) { fails++; printf("FAIL: %s\n", what); } }
static std::vector<uint8_t> hx(const char *s) {
  std::vector<uint8_t> v; unsigned x; int n;
  while (sscanf(s, " %2x%n", &x, &n) == 1) { v.push_back((uint8_t)x); s += n; }
  return v;
}
static bool bytesAre(const uint8_t *b, size_t n, const char *h) {
  bool ok = std::vector<uint8_t>(b, b + n) == hx(h);
  if (!ok) { printf("  got:"); for (size_t i = 0; i < n; i++) printf(" %02X", b[i]); printf("\n  want: %s\n", h); }
  return ok;
}
static bool sentIs(const char *h) { bool ok = bytesAre(sent.data(), sent.size(), h); sent.clear(); return ok; }
static void feed(const char *h) { auto v = hx(h); fromAc.insert(fromAc.end(), v.begin(), v.end()); }
static void run(int n = 1) { for (int i = 0; i < n; i++) { haierProtocol().loop(); fake_ms += 1; } }
static void later(uint32_t ms) { fake_ms += ms; run(); }
static void answer(const char *h) { feed(h); run(); }
static bool near(float a, float b) { return a > b - 0.01f && a < b + 0.01f; }

// ---- Vectors (oracle unless a test.cpp line is named).
static const char *PROBE = "FF FF 0A 00 00 00 00 00 00 01 4D 01 59";
static const char *PROBE_CRC = "FF FF 0A 40 00 00 00 00 00 01 4D 01 99 B3 B4";  // test.cpp:85
static const char *VERSION = "FF FF 0A 00 00 00 00 00 00 61 00 07 72";
static const char *VERSION_CRC = "FF FF 0A 40 00 00 00 00 00 61 00 07 B2 FF 55 01";
static const char *DEVICE_ID = "FF FF 08 00 00 00 00 00 00 70 78";
static const char *DEVICE_ID_CRC = "FF FF 08 40 00 00 00 00 00 70 B8 86 41";
static const char *VER_RESP =  // 38 data bytes, capability byte 37 = 04 (CRC)
    "FF FF 2E 00 00 00 00 00 00 62 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 "
    "00 00 00 00 00 00 00 00 00 00 04 94";
static const char *ID_RESP = "FF FF 0C 40 00 00 00 00 00 71 00 00 00 00 BD DA 39";
static const char *INVALID = "FF FF 0A 00 00 00 00 00 00 03 00 01 0E";
// smartAir2: on, cool, fan high, vertical swing, 24 C, room 25; and the same switched off.
static const char *SA_STATUS =
    "FF FF 22 00 00 00 00 00 00 02 6D 01 00 19 00 00 00 7F 00 00 00 00 00 01 00 00 00 00 00 01 00 30 00 00 00 08 64";
static const char *SA_STATUS_OFF =
    "FF FF 22 00 00 00 00 00 00 02 6D 01 00 19 00 00 00 7F 00 00 00 00 00 01 00 00 00 00 00 00 00 30 00 00 00 08 63";
static const char *SA_SET_HEAT =  // heat, 22.5 C, fan low, swing both
    "FF FF 22 00 00 00 00 00 00 01 4D 5F 00 19 00 00 00 00 00 00 00 00 00 02 00 02 00 01 00 21 00 20 00 00 00 06 34";
static const char *SA_SET_TURBO =
    "FF FF 22 00 00 00 00 00 00 01 4D 5F 00 19 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 01 00 32 00 00 00 08 24";
static const char *SA_SET_QUIET =
    "FF FF 22 00 00 00 00 00 00 01 4D 5F 00 19 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 01 00 34 00 00 00 08 26";
static const char *SA_STATUS_QUIET =
    "FF FF 22 00 00 00 00 00 00 02 6D 01 00 19 00 00 00 7F 00 00 00 00 00 01 00 00 00 00 00 01 00 34 00 00 00 08 68";
// smartAir2 in heat (the settings of SA_SET_HEAT), the same with the 10 C bit, and the set frame that switches it on.
static const char *SA_HEAT_ST =
    "FF FF 22 00 00 00 00 00 00 02 6D 01 00 19 00 00 00 7F 00 00 00 00 00 02 00 02 00 01 00 21 00 20 00 00 00 06 76";
static const char *SA_10C_ST =
    "FF FF 22 00 00 00 00 00 00 02 6D 01 00 19 00 00 00 7F 00 00 00 00 00 02 00 02 00 01 00 61 00 20 00 00 00 06 B6";
static const char *SA_SET_10C =
    "FF FF 22 00 00 00 00 00 00 01 4D 5F 00 19 00 00 00 00 00 00 00 00 00 02 00 02 00 01 00 61 00 20 00 00 00 06 74";
// Set frames built from SA_10C_ST, the 10 C bit kept: 24 C; cool; switched off with 24 C. Then turbo, which ends it.
static const char *SA_SET_10C_T24 =
    "FF FF 22 00 00 00 00 00 00 01 4D 5F 00 19 00 00 00 00 00 00 00 00 00 02 00 02 00 01 00 41 00 20 00 00 00 08 56";
static const char *SA_SET_10C_COOL =
    "FF FF 22 00 00 00 00 00 00 01 4D 5F 00 19 00 00 00 00 00 00 00 00 00 01 00 02 00 01 00 61 00 20 00 00 00 06 73";
static const char *SA_SET_10C_OFF =
    "FF FF 22 00 00 00 00 00 00 01 4D 5F 00 19 00 00 00 00 00 00 00 00 00 02 00 02 00 01 00 40 00 20 00 00 00 08 55";
static const char *SA_SET_10C_TURBO =
    "FF FF 22 00 00 00 00 00 00 01 4D 5F 00 19 00 00 00 00 00 00 00 00 00 02 00 02 00 01 00 21 00 22 00 00 00 06 36";
static const char *SA_ON ="FF FF 0A 00 00 00 00 00 00 01 4D 02 5A";
static const char *SA_OFF = "FF FF 0A 00 00 00 00 00 00 01 4D 03 5B";
// hOn: on, cool, fan auto, vane 6, 22 C, room 23.5, outdoor -5; the same off; the same self cleaning.
static const char *HON_STATUS =
    "FF FF 2A 40 00 00 00 00 00 02 6D 01 06 06 25 00 02 01 00 00 00 00 2F 32 3B 00 00 00 00 00 00 00 00 00 00 00 00 "
    "00 00 00 00 00 00 00 AA E1 F7";
static const char *HON_STATUS_OFF =
    "FF FF 2A 40 00 00 00 00 00 02 6D 01 06 06 25 00 02 00 00 00 00 00 2F 32 3B 00 00 00 00 00 00 00 00 00 00 00 00 "
    "00 00 00 00 00 00 00 A9 63 09";
static const char *HON_CLEANING =
    "FF FF 2A 40 00 00 00 00 00 02 6D 01 06 06 25 00 02 01 00 00 00 10 2F 32 3B 00 00 00 00 00 00 00 00 00 00 00 00 "
    "00 00 00 00 00 00 00 BA ED 3A";
// The self clean frame built from HON_STATUS_OFF (oracle): set point byte 06, vanes centre, dry, on, no beep, self
// clean bit.
static const char *HON_SELF_CLEAN_SET = "FF FF 14 40 00 00 00 00 00 01 60 01 06 06 45 00 02 81 00 00 00 10 9A A5 93";
// HON_STATUS with the fast bit, with the quiet bit, and in fan-only mode (fan high).
static const char *HON_STATUS_TURBO =
    "FF FF 2A 40 00 00 00 00 00 02 6D 01 06 06 25 00 02 09 00 00 00 00 2F 32 3B 00 00 00 00 00 00 00 00 00 00 00 00 "
    "00 00 00 00 00 00 00 B2 B6 08";
static const char *HON_STATUS_QUIET =
    "FF FF 2A 40 00 00 00 00 00 02 6D 01 06 06 25 00 02 11 00 00 00 00 2F 32 3B 00 00 00 00 00 00 00 00 00 00 00 00 "
    "00 00 00 00 00 00 00 BA 4E 09";
static const char *HON_STATUS_FAN =
    "FF FF 2A 40 00 00 00 00 00 02 6D 01 06 06 C1 00 02 01 00 00 00 00 2F 32 3B 00 00 00 00 00 00 00 00 00 00 00 00 "
    "00 00 00 00 00 00 00 46 E1 58";
static const char *HON_SET_HEAT =  // heat, 21.5 C, fan low, swing both, no beep
    "FF FF 14 40 00 00 00 00 00 01 60 01 05 0C 83 00 06 81 00 07 00 00 D8 F9 20";
static const char *HON_SET_HEAT_ST =  // the status that reports those settings
    "FF FF 2A 40 00 00 00 00 00 02 6D 01 05 0C 83 00 06 81 00 07 00 00 2F 32 3B 00 00 00 00 00 00 00 00 00 00 00 00 "
    "00 00 00 00 00 00 00 98 61 D6";
static const char *HON_SET_NOSWING = "FF FF 14 40 00 00 00 00 00 01 60 01 05 06 83 00 06 81 00 00 00 00 CB 98 EF";
static const char *HON_ON = "FF FF 0C 40 00 00 00 00 00 01 5D 01 00 01 AC BD FB";
static const char *HON_OFF = "FF FF 0C 40 00 00 00 00 00 01 5D 01 00 00 AB 7D 3A";
static const char *ALARM = "FF FF 12 40 00 00 00 00 00 04 0F 5A 00 00 00 00 00 00 00 00 BF 0A 33";
static const char *CONFIRM_CRC = "FF FF 08 40 00 00 00 00 00 05 4D 61 80";
static const char *LIB_STUFFED = "FF FF 0D 40 00 00 00 00 00 01 4D 01 FF 55 BB FF 55 FF 55 D1 3C";  // test.cpp:174
static const char *CAPTURE =  // test.cpp TEST 9: CRC FF49 sent without the 55
    "FF FF 32 40 00 00 00 00 00 02 6D 01 06 0A 81 00 02 00 14 00 00 00 00 00 00 00 00 03 03 03 2A 32 56 00 00 08 00 "
    "00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 4C FF 49";

// hOn: the status of HON_SET_HEAT_ST with the 10 C bit, and set frames built from it, the bit kept: 24 C; cool;
// switched off with 24 C.
static const char *HON_10C_ST =
    "FF FF 2A 40 00 00 00 00 00 02 6D 01 05 0C 83 00 07 81 00 07 00 00 2F 32 3B 00 00 00 00 00 00 00 00 00 00 00 00 "
    "00 00 00 00 00 00 00 99 E1 D5";
static const char *HON_SET_10C_T24 = "FF FF 14 40 00 00 00 00 00 01 60 01 08 0C 83 00 03 81 00 07 00 00 D8 56 B1";
static const char *HON_SET_10C_COOL = "FF FF 14 40 00 00 00 00 00 01 60 01 05 0C 23 00 07 81 00 07 00 00 79 50 2B";
static const char *HON_SET_10C_OFF = "FF FF 14 40 00 00 00 00 00 01 60 01 08 0C 83 00 03 80 00 07 00 00 D7 96 8C";

// Frames a fresh receiver finds in these bytes.
static int framesIn(const char *h) {
  HaierReceiver r;
  int found = 0;
  for (uint8_t b : hx(h))
    if (r.push(b)) found++;
  return found;
}

static void testFrames() {
  uint8_t out[HAIER_WIRE_MAX];
  const uint8_t status[] = {0x4D, 0x01}, version[] = {0x00, 0x07};
  size_t n = haierBuild(HAIER_T_CONTROL, status, 2, false, out);
  expect(bytesAre(out, n, PROBE), "probe_no_crc");
  n = haierBuild(HAIER_T_CONTROL, status, 2, true, out);
  expect(bytesAre(out, n, PROBE_CRC), "probe_crc");
  n = haierBuild(HAIER_T_VERSION, version, 2, false, out);
  expect(bytesAre(out, n, VERSION), "version_query");
  n = haierBuild(HAIER_T_VERSION, version, 2, true, out);
  expect(bytesAre(out, n, VERSION_CRC), "version_query with a stuffed CRC byte");
  // The device id request carries no data (ESPHome hon_climate.cpp:506-507).
  n = haierBuild(HAIER_T_DEVICE_ID, nullptr, 0, false, out);
  expect(bytesAre(out, n, DEVICE_ID), "device_id_query");
  uint8_t big[HAIER_MAX_DATA + 1] = {0};
  expect(haierBuild(HAIER_T_CONTROL, big, sizeof(big), false, out) == 0, "too much data refused");

  // stuffing_roundtrip: data 4D 01 FF BB FF, whose checksum is FF as well.
  const uint8_t data[] = {0x4D, 0x01, 0xFF, 0xBB, 0xFF};
  n = haierBuild(HAIER_T_CONTROL, data, sizeof(data), true, out);
  expect(bytesAre(out, n, LIB_STUFFED), "stuffing_roundtrip: build");
  uint8_t logical[HAIER_WIRE_MAX] = {0xFF, 0xFF};
  int len = haierUnstuff(out + 2, n - 2, logical + 2);
  expect(len == static_cast<int>(n - 2 - 3), "stuffing_roundtrip: three 55 removed");
  expect(haierFrameValid(logical, len + 2), "stuffing_roundtrip: valid checksum and CRC");
  expect(!memcmp(logical + HAIER_OFS_DATA, data, sizeof(data)), "stuffing_roundtrip: data");
  logical[len + 1] ^= 1;
  expect(!haierFrameValid(logical, len + 2), "bad CRC refused");
  logical[len + 1] ^= 1;
  logical[HAIER_OFS_DATA] ^= 1;
  expect(!haierFrameValid(logical, len + 2), "bad checksum refused");
  const uint8_t broken[] = {0x01, 0xFF, 0x02};
  uint8_t tmp[3];
  expect(haierUnstuff(broken, 3, tmp) == -1, "FF without 55 refused");

  // Library vectors: CRC bytes of FF with and without their 55.
  expect(framesIn(LIB_STUFFED) == 1, "rx stuffed frame");
  expect(framesIn(CAPTURE) == 1, "rx captured status");
  static const char *HEAD = "FF FF 0D 40 00 00 00 00 00 01 4D 01 02 ";
  static const char *TAILS[] = {"00 96 34 FF 55 1F",  "00 96 34 FF 1F",    "7C 03 1D 50 FF 55",
                                "7C 03 1D 50 FF",     "7F D7 F4 FF 55 FF 55", "7F D7 F4 FF FF",
                                "E7 D6 5B FF 55 55",  "E7 D6 5B FF 55"};
  for (const char *t : TAILS) {
    std::string s = std::string(HEAD) + t;
    expect(framesIn(s.c_str()) == 1, t);
  }
  expect(framesIn("FF FF 0D 40 00 00 00 00 00 01 4D 01 02 00 96 34 12 34") == 0, "rx bad CRC");

  // Garbage, extra FF bytes, a broken frame running into the next start.
  std::string s = std::string("00 FF 13 FF ") + PROBE;
  expect(framesIn(s.c_str()) == 1, "rx garbage before a frame");
  s = std::string("FF FF 0A 00 00 FF ") + PROBE;
  expect(framesIn(s.c_str()) == 1, "rx restart inside a broken frame");

  // probe()
  uint8_t pr[32];
  size_t pn = haierProtocol().probe(pr, sizeof(pr));
  expect(bytesAre(pr, pn, PROBE), "probe is the status query");
  expect(haierProtocol().probe(pr, 12) == 0, "probe needs 13 bytes");
}

static void testSmartair2() {
  AcProtocol &p = haierProtocol();
  String err, ex;
  cfg.haier_variant = 0;
  expect(p.id() == PROTO_HAIER, "id");
  expect(p.line().baud == 9600 && p.line().parity == 'N' && p.line().data_bits == 8 && p.line().stop_bits == 1,
         "line 9600 8N1");
  p.begin();
  expect(!(p.caps() & CAP_OUTDOOR) && (p.caps() & CAP_HALF_DEG), "smartAir2 caps");
  expect((p.caps() & CAP_TURBO) && (p.caps() & CAP_QUIET), "turbo and quiet caps");
  ClimateCommand c;
  c.mode = CL_HEAT;
  expect(!p.apply(c, err), "apply refused without a status");
  run();
  expect(sentIs(VERSION), "version first");
  answer(INVALID);  // any answer moves on
  later(2000);
  expect(sentIs(PROBE), "then the status query");
  expect(p.frameSeen(), "frame seen");
  answer(SA_STATUS);
  const ClimateState &st = p.state();
  expect(p.linkUp() && st.valid && st.mode == CL_COOL && st.target == 24.0f, "state: cool 24");
  expect(st.fan == CF_HIGH && st.swing == CS_VERTICAL && near(st.room, 25.0f) && std::isnan(st.outdoor),
         "state: fan, swing, room");
  p.extrasJson(ex);
  expect(!strcmp(ex.c_str(), "{\"power\":true,\"turbo\":false,\"quiet\":false,\"health\":false,\"heat_10c\":false,"
                             "\"display\":false}"),
         "extras json");

  c.target = 22.5f;
  c.fan = CF_LOW;
  c.swing = CS_BOTH;
  expect(p.apply(c, err), "apply heat");
  later(400);
  expect(sentIs(SA_SET_HEAT), "set frame 4D 5F");
  answer(SA_STATUS);
  later(5000);
  expect(sentIs(PROBE), "poll after 5 s");
  answer(SA_STATUS);

  expect(p.applyExtra("turbo", "on", err), "turbo on");
  expect(!p.applyExtra("sleep", "on", err), "no sleep in smartAir2");
  expect(!p.applyExtra("turbo", "maybe", err), "bad switch value");
  ExtraInfo info;
  for (const char *k : {"power", "turbo", "quiet", "health", "heat_10c"})
    expect(p.extraInfo(k, info) && info.kind == EX_BOOL && info.available, k);
  expect(!p.extraInfo("sleep", info), "no sleep described in smartAir2");
  later(400);
  expect(sentIs(SA_SET_TURBO), "turbo set frame");
  answer(SA_STATUS);

  // A set frame without an answer: six sends 500 ms apart, then polling goes on.
  c = ClimateCommand();
  c.mode = CL_HEAT;
  c.target = 22.5f;
  c.fan = CF_LOW;
  c.swing = CS_BOTH;
  expect(p.apply(c, err), "apply again");
  later(400);
  expect(sentIs(SA_SET_HEAT), "send 1");
  for (int i = 2; i <= 6; i++) {
    later(500);
    expect(sentIs(SA_SET_HEAT), "repeat");
  }
  later(500);
  expect(sent.empty(), "given up after six sends");
  run();
  expect(sentIs(PROBE), "poll after giving up");
  answer(SA_STATUS);

  // Turbo and quiet are fan values; a fan speed clears them.
  c = ClimateCommand();
  c.fan = CF_TURBO;
  expect(p.apply(c, err), "fan turbo");
  later(400);
  expect(sentIs(SA_SET_TURBO), "fan turbo sets the turbo flag");
  answer(SA_STATUS);
  c.fan = CF_QUIET;
  expect(p.apply(c, err), "fan quiet");
  later(400);
  expect(sentIs(SA_SET_QUIET), "fan quiet sets the quiet flag");
  answer(SA_STATUS_QUIET);
  expect(st.fan == CF_QUIET, "quiet read as the fan value");
  c.fan = CF_HIGH;
  expect(p.apply(c, err), "fan high");
  later(400);
  expect(sent.size() == 37 && !(sent[12 + 19] & 0x06), "a fan speed clears turbo and quiet");
  sent.clear();
  answer(SA_STATUS);
  expect(st.fan == CF_HIGH, "fan byte again");

  // 10 C heat: heat mode only; the bit goes back as reported unless heat_10c or turbo, quiet, sleep change it.
  answer(SA_HEAT_ST);
  expect(p.applyExtra("heat_10c", "on", err), "10 C on");
  later(400);
  expect(sentIs(SA_SET_10C), "10 C bit set");
  answer(SA_10C_ST);
  p.extrasJson(ex);
  expect(strstr(ex.c_str(), "\"heat_10c\":true") != nullptr, "10 C reported");
  c = ClimateCommand();
  c.target = 24.0f;
  expect(p.apply(c, err), "set point while 10 C");
  later(400);
  expect(sentIs(SA_SET_10C_T24), "a set point keeps the 10 C bit");
  answer(SA_10C_ST);
  c = ClimateCommand();
  c.mode = CL_COOL;
  expect(p.apply(c, err), "mode change while 10 C");
  later(400);
  expect(sentIs(SA_SET_10C_COOL), "a mode change keeps the 10 C bit");
  answer(SA_10C_ST);
  c.mode = CL_OFF;
  c.target = 24.0f;  // with a set point, so that a set frame carries the power off
  expect(p.apply(c, err), "off while 10 C");
  later(400);
  expect(sentIs(SA_SET_10C_OFF), "power off keeps the 10 C bit");
  answer(SA_10C_ST);
  expect(p.applyExtra("heat_10c", "off", err), "10 C off");
  later(400);
  expect(sentIs(SA_SET_HEAT), "heat_10c off clears the bit");
  answer(SA_10C_ST);
  c = ClimateCommand();
  c.fan = CF_TURBO;
  expect(p.apply(c, err), "turbo while 10 C");
  later(400);
  expect(sentIs(SA_SET_10C_TURBO), "turbo ends 10 C");
  answer(SA_HEAT_ST);
  expect(p.applyExtra("heat_10c", "on", err), "10 C queued");
  c = ClimateCommand();
  c.mode = CL_COOL;
  expect(p.apply(c, err), "cool before the 10 C command left");
  later(400);
  expect(sent.size() == 37 && sent[12 + 11] == 1 && !(sent[12 + 17] & 0x40), "no 10 C set outside heat");
  sent.clear();
  answer(SA_STATUS);
  expect(!p.applyExtra("heat_10c", "on", err), "no 10 C in cool mode");

  // "10 C on" queued on a unit that has the bit, then a change to cool before it left: the bit is cleared.
  answer(SA_10C_ST);
  expect(p.applyExtra("heat_10c", "on", err), "10 C on while the bit is set");
  c = ClimateCommand();
  c.mode = CL_COOL;
  expect(p.apply(c, err), "cool after the queued 10 C on");
  later(400);
  expect(sent.size() == 37 && sent[12 + 11] == 1 && !(sent[12 + 17] & 0x40), "10 C bit cleared outside heat");
  sent.clear();

  // A queued "10 C off" outlives turbo switched on and off again, by the extra or by the fan values.
  answer(SA_10C_ST);
  expect(p.applyExtra("heat_10c", "off", err) && p.applyExtra("turbo", "on", err) &&
             p.applyExtra("turbo", "off", err),
         "10 C off, turbo on, turbo off");
  later(400);
  expect(sentIs(SA_SET_HEAT), "10 C off kept after turbo on and off");
  answer(SA_10C_ST);
  ClimateCommand fanTurbo, fanLow;
  fanTurbo.fan = CF_TURBO;
  fanLow.fan = CF_LOW;
  expect(p.applyExtra("heat_10c", "off", err) && p.apply(fanTurbo, err) && p.apply(fanLow, err),
         "10 C off, fan turbo, fan low");
  later(400);
  expect(sentIs(SA_SET_HEAT), "10 C off kept after fan turbo and a fan speed");

  // A queued "quiet off" outlives turbo switched on and off again in the same way.
  answer(SA_STATUS_QUIET);
  expect(p.applyExtra("quiet", "off", err) && p.applyExtra("turbo", "on", err) && p.applyExtra("turbo", "off", err),
         "quiet off, turbo on, turbo off");
  later(400);
  expect(sent.size() == 37 && !(sent[12 + 19] & 0x06), "quiet off kept after turbo on and off");
  sent.clear();
  answer(SA_STATUS);

  // An auto fan queued before a change to fan mode is dropped, not held against it.
  c = ClimateCommand();
  c.fan = CF_AUTO;
  expect(p.apply(c, err), "auto fan in cool");
  c = ClimateCommand();
  c.mode = CL_FAN;
  expect(p.apply(c, err), "fan mode after a queued auto fan");
  later(400);
  expect(sent.size() == 37 && sent[12 + 11] == 3 && sent[12 + 13] == 1, "fan mode with the fan-only speed");
  sent.clear();
  answer(SA_STATUS);

  // Power frames.
  c = ClimateCommand();
  c.mode = CL_OFF;
  expect(p.apply(c, err), "apply off");
  later(400);
  expect(sentIs(SA_OFF), "power off 4D 03");
  answer(SA_STATUS_OFF);
  expect(st.mode == CL_OFF && st.valid, "state off");
  expect(!p.applyExtra("turbo", "on", err), "no turbo while off");
  c = ClimateCommand();
  c.fan = CF_TURBO;
  expect(!p.apply(c, err), "no fan turbo while off");
  c.fan = CF_QUIET;
  expect(!p.apply(c, err), "no fan quiet while off");
  expect(p.applyExtra("power", "on", err), "power on");
  later(400);
  expect(sentIs(SA_ON), "power on 4D 02");
  answer(SA_STATUS);

  // The link drops while a set frame waits for its answer: no repeat, a poll instead.
  c = ClimateCommand();
  c.mode = CL_HEAT;
  c.target = 22.5f;
  c.fan = CF_LOW;
  c.swing = CS_BOTH;
  expect(p.apply(c, err), "apply before the silence");
  later(400);
  expect(sentIs(SA_SET_HEAT), "set frame on the wire");
  later(16000);
  expect(sentIs(PROBE), "set frame dropped with the link");
  answer(SA_STATUS);
  later(500);
  expect(sent.empty(), "nothing is repeated after the link is back");

  // Refusals.
  c = ClimateCommand();
  c.mode = CL_FAN;
  c.fan = CF_AUTO;
  expect(!p.apply(c, err), "no auto fan in fan mode");
  c = ClimateCommand();
  c.target = 15.5f;
  expect(!p.apply(c, err), "below 16 refused");
  c.target = 30.5f;
  expect(!p.apply(c, err), "above 30 refused");
  c.target = 16.0f;
  expect(p.apply(c, err), "16 accepted");
  c.target = 30.0f;
  expect(p.apply(c, err), "30 accepted");
  c.target = 22.2222f;  // 72 F, rounded to the half degree
  expect(p.apply(c, err), "72 F accepted");
  c.target = 30.2222f;
  expect(p.apply(c, err), "a converted value at the limit accepted");
  tplDumpModule(p);
  float lo = 0, hi = 0;
  p.targetRange(CL_HEAT, lo, hi);
  expect(lo == 16.0f && hi == 30.0f, "target range");
  expect(p.extraReadOnly("self_clean") && p.extraReadOnly("sterilize_clean") && !p.extraReadOnly("health"), "readings");

  // Silence: the queued command goes with the link.
  fake_ms += 16000;
  expect(!p.linkUp(), "link down after silence");
  run();
  expect(sentIs(PROBE), "poll goes on, no set frame");
  expect(!p.apply(c, err), "apply refused without a link");
  // A minute without status: start over.
  later(60000);
  expect(sentIs(VERSION), "version again after 60 s");

  // Listen-only: nothing is sent, frames still count and decode.
  p.setListenOnly(true);
  uint32_t before = p.trafficCount();
  feed(SA_STATUS_OFF);
  fake_ms += 20000;
  run(5);
  expect(sent.empty(), "listen-only sends nothing");
  expect(p.trafficCount() == before + 1 && st.mode == CL_OFF, "listen-only decodes");
  expect(!p.apply(c, err) && !p.applyExtra("turbo", "on", err), "listen-only refuses commands");

  // A frame that stops growing is dropped after 300 ms.
  before = p.trafficCount();
  answer("FF FF 22 00 00 00 00 00 00 02");
  later(300);
  answer(SA_STATUS);
  expect(p.trafficCount() == before + 11 && st.mode == CL_COOL, "partial frame dropped");

  p.setListenOnly(false);
  run();
  expect(sentIs(VERSION), "starts over when sending is allowed");
  // No answer at all: three sends 2 s apart, then the status query without a version.
  later(2000);
  expect(sentIs(VERSION), "version repeat 1");
  later(2000);
  expect(sentIs(VERSION), "version repeat 2");
  later(2000);
  run();
  expect(sentIs(PROBE), "status after an unanswered version");
  p.end();
}

static void testHon() {
  AcProtocol &p = haierProtocol();
  String err, ex;
  cfg.haier_variant = 1;
  fake_ms += 1000;
  fromAc.clear();
  sent.clear();
  p.begin();
  expect(p.caps() & CAP_OUTDOOR, "hOn caps");
  expect(!p.frameSeen(), "frame seen counts from begin");
  run();
  expect(sentIs(VERSION), "hOn version without CRC");
  answer(INVALID);
  later(9000);
  expect(sent.empty(), "waits 10 s after INVALID");
  later(1000);
  expect(sentIs(VERSION), "version again");
  answer(VER_RESP);
  later(2000);
  expect(sentIs(DEVICE_ID_CRC), "device id with CRC");
  answer(ID_RESP);
  later(2000);
  expect(sentIs(PROBE_CRC), "status query with CRC");
  answer(HON_STATUS);
  const ClimateState &st = p.state();
  expect(st.valid && st.mode == CL_COOL && st.target == 22.0f && st.fan == CF_AUTO && st.swing == CS_OFF,
         "hOn state");
  expect(near(st.room, 23.5f) && near(st.outdoor, -5.0f) && st.error == 0, "hOn sensors");
  p.extrasJson(ex);
  expect(!strcmp(ex.c_str(), "{\"power\":true,\"turbo\":false,\"quiet\":false,\"health\":false,\"heat_10c\":false,"
                             "\"display\":true,\"sleep\":false,\"self_clean\":false,\"sterilize_clean\":false,"
                             "\"beeper\":false,\"fahrenheit\":false,\"lock_remote\":false,\"vertical_louver\":6,"
                             "\"horizontal_louver\":0}"),
         "hOn extras json");
  ExtraInfo info;
  expect(p.extraInfo("sleep", info) && info.kind == EX_BOOL, "hOn sleep described");
  expect(!p.extraInfo("self_clean", info) && !p.extraInfo("sterilize_clean", info), "readings not described");

  ClimateCommand c;
  c.mode = CL_HEAT;
  c.target = 21.5f;
  c.fan = CF_LOW;
  c.swing = CS_BOTH;
  expect(p.apply(c, err), "hOn apply heat");
  later(400);
  expect(sentIs(HON_SET_HEAT), "set frame 60 01");
  answer(HON_SET_HEAT_ST);
  c = ClimateCommand();
  c.swing = CS_OFF;
  expect(p.apply(c, err), "swing off");
  later(400);
  expect(sentIs(HON_SET_NOSWING), "vanes back to their last positions");
  answer(HON_STATUS);

  c = ClimateCommand();
  c.mode = CL_OFF;
  expect(p.apply(c, err), "hOn off");
  later(400);
  expect(sentIs(HON_OFF), "power off 5D 01");
  answer(HON_STATUS_OFF);
  expect(p.applyExtra("power", "on", err), "hOn on");
  later(400);
  expect(sentIs(HON_ON), "power on 5D 01");
  answer(HON_STATUS);

  // The 10 C bit goes back as reported through a set point, a mode change and power off.
  answer(HON_10C_ST);
  c = ClimateCommand();
  c.target = 24.0f;
  expect(p.apply(c, err), "hOn set point while 10 C");
  later(400);
  expect(sentIs(HON_SET_10C_T24), "hOn set point keeps the 10 C bit");
  answer(HON_10C_ST);
  c = ClimateCommand();
  c.mode = CL_COOL;
  expect(p.apply(c, err), "hOn mode change while 10 C");
  later(400);
  expect(sentIs(HON_SET_10C_COOL), "hOn mode change keeps the 10 C bit");
  answer(HON_10C_ST);
  c.mode = CL_OFF;
  c.target = 24.0f;
  expect(p.apply(c, err), "hOn off while 10 C");
  later(400);
  expect(sentIs(HON_SET_10C_OFF), "hOn power off keeps the 10 C bit");
  answer(HON_STATUS);

  // "10 C on" queued on a unit that has the bit, then a change to cool before it left: the bit is cleared
  // (control byte 4 bit 0x01, byte 2 bits 5-7 = 1 for cool).
  answer(HON_10C_ST);
  expect(p.applyExtra("heat_10c", "on", err), "hOn 10 C on while the bit is set");
  c = ClimateCommand();
  c.mode = CL_COOL;
  expect(p.apply(c, err), "hOn cool after the queued 10 C on");
  later(400);
  expect(sent.size() > 16 && (sent[12 + 2] & 0xE0) == 0x20 && !(sent[12 + 4] & 0x01), "hOn 10 C bit cleared");
  sent.clear();
  answer(HON_STATUS);

  // Turbo and quiet are read as fan values and refused in fan-only mode.
  answer(HON_STATUS_TURBO);
  expect(st.fan == CF_TURBO, "hOn turbo read as the fan value");
  answer(HON_STATUS_QUIET);
  expect(st.fan == CF_QUIET, "hOn quiet read as the fan value");
  answer(HON_STATUS_FAN);
  expect(st.mode == CL_FAN && st.fan == CF_HIGH, "hOn fan-only");
  c = ClimateCommand();
  c.fan = CF_TURBO;
  expect(!p.apply(c, err), "no fan turbo in hOn fan-only mode");
  c.fan = CF_QUIET;
  expect(!p.apply(c, err), "no fan quiet in hOn fan-only mode");
  expect(!p.applyExtra("turbo", "on", err) && !p.applyExtra("quiet", "on", err), "no turbo, quiet extras either");
  answer(HON_STATUS);

  answer(ALARM);
  expect(sentIs(CONFIRM_CRC), "alarm confirmed");
  // The confirmation starts the 400 ms cooldown too.
  c = ClimateCommand();
  c.swing = CS_VERTICAL;
  expect(p.apply(c, err), "command right after a confirmation");
  later(390);
  expect(sent.empty(), "waits out the cooldown of the confirmation");
  later(20);
  expect(!sent.empty(), "then sends");
  sent.clear();
  answer(HON_STATUS);
  answer(HON_CLEANING);
  p.extrasJson(ex);
  expect(strstr(ex.c_str(), "\"self_clean\":true") != nullptr, "self clean reported");

  p.setListenOnly(true);
  sent.clear();
  answer(ALARM);
  expect(sent.empty(), "listen-only does not confirm");
  p.setListenOnly(false);
  p.end();

  // The captured status of a real unit.
  fake_ms += 1000;
  p.begin();
  answer(CAPTURE);
  expect(st.valid && st.mode == CL_OFF && st.target == 22.0f && st.fan == CF_HIGH, "captured status");
  p.end();
}

// hOn: version, device id and first status, with the unit off.
// hOn, unit on, ready for commands.
static void startHon() {
  cfg.haier_variant = 1;
  fake_ms += 1000;
  fromAc.clear();
  haierProtocol().begin();
  run();
  answer(VER_RESP);
  later(2000);
  answer(ID_RESP);
  later(2000);
  answer(HON_STATUS);
  sent.clear();
}

static void startHonOff() {
  cfg.haier_variant = 1;
  fake_ms += 1000;
  fromAc.clear();
  haierProtocol().begin();
  run();
  answer(VER_RESP);
  later(2000);
  answer(ID_RESP);
  later(2000);
  answer(HON_STATUS_OFF);
  sent.clear();
}

static void testSelfClean() {
  AcProtocol &p = haierProtocol();
  String err;
  startHonOff();
  expect(p.caps() & CAP_SELF_CLEAN, "hOn can start a self clean");
  expect(p.startSelfClean(err), "queued while off");
  expect(!p.startSelfClean(err), "not twice");
  expect(p.selfCleanOutcome() == CSEND_PENDING, "pending before the frame");
  later(400);
  expect(sentIs(HON_SELF_CLEAN_SET), "group frame 60 01");
  expect(p.selfCleanOutcome() == CSEND_SENT, "sent");
  answer(HON_CLEANING);
  expect(!p.startSelfClean(err), "refused while cleaning");
  answer(HON_STATUS);  // the clean is over, the unit still on
  later(400);
  expect(sent.empty(), "the dongle does not switch the unit off");
  p.end();
  expect(p.selfCleanOutcome() == CSEND_SENT, "a sent clean stays sent");

  // A command of the user before the frame takes its place.
  startHonOff();
  expect(p.startSelfClean(err), "queued");
  ClimateCommand c;
  c.swing = CS_VERTICAL;
  expect(p.apply(c, err), "user command");
  expect(p.selfCleanOutcome() == CSEND_REPLACED, "dropped by the command");
  p.end();

  // A TCP bridge client before the frame; a module that stops before the frame.
  startHonOff();
  expect(p.startSelfClean(err), "queued");
  p.setPaused(true);
  expect(p.selfCleanOutcome() == CSEND_SILENCED, "dropped by the pause");
  p.setPaused(false);
  p.end();
  startHonOff();
  expect(p.startSelfClean(err), "queued");
  p.end();
  expect(p.selfCleanOutcome() == CSEND_NO_LINK, "dropped with the module");

  // Switched on between the request and the frame: nothing is sent.
  startHonOff();
  expect(p.startSelfClean(err), "queued");
  answer(HON_STATUS);
  later(400);
  expect(sent.empty(), "no clean for a running unit");
  expect(p.selfCleanOutcome() == CSEND_RUNNING, "dropped: unit running");
  expect(!p.startSelfClean(err), "refused while on");
  p.end();

  cfg.haier_variant = 0;
  p.begin();
  expect(!(p.caps() & CAP_SELF_CLEAN) && !p.startSelfClean(err), "smartAir2: not supported");
  p.end();
}

// "clean_start" as a command: capability, the frame byte for byte, the reading, the refusals.
static void testCleanStartCommand() {
  AcProtocol &p = haierProtocol();
  String err, ex;
  std::vector<JsonField> in;
  std::string why;
  ApiCommand c;
  startHonOff();
  expect(apiParseObject("{\"clean_start\":true}", in, why) && apiParseCommand(in, p, {}, -1, c, why) && c.cleanStart,
         "clean_start understood");
  expect(apiCapabilitiesJson(&p, {}).find("\"clean_command\":true") != std::string::npos, "hOn: offered");
  expect(p.startSelfClean(err), "queued");
  expect(!p.startSelfClean(err) && !strcmp(err.c_str(), "a command is under way"), "not twice");
  later(400);
  expect(sentIs(HON_SELF_CLEAN_SET), "group frame 60 01, byte for byte");
  answer(HON_CLEANING);
  p.extrasJson(ex);
  expect(strstr(ex.c_str(), "\"self_clean\":true") != nullptr, "reported running");
  expect(!p.startSelfClean(err) && !strcmp(err.c_str(), "self clean only while the unit is off"), "unit on");
  p.end();

  // Off with the cleaning bit set: HON_STATUS_OFF with HON_CLEANING's data byte 11.
  startHonOff();
  const std::vector<uint8_t> off = hx(HON_STATUS_OFF);
  std::vector<uint8_t> data(off.begin() + HAIER_OFS_DATA, off.begin() + HAIER_OFS_DATA + 34);
  data[11] = 0x10;
  uint8_t frame[HAIER_WIRE_MAX];
  const size_t n = haierBuild(HAIER_T_STATUS, data.data(), data.size(), true, frame);
  fromAc.insert(fromAc.end(), frame, frame + n);
  run();
  expect(!p.startSelfClean(err) && !strcmp(err.c_str(), "a cleaning cycle is running"), "already cleaning");
  p.end();

  cfg.haier_variant = 0;
  p.begin();
  expect(apiCapabilitiesJson(&p, {}).find("\"clean_command\":false") != std::string::npos, "smartAir2: not offered");
  expect(!p.startSelfClean(err) && !strcmp(err.c_str(), "not supported"), "smartAir2: refused");
  p.end();
}

// Receive-only wiring: commands and self clean are refused and nothing is written. An echo of the module's own frame
// does not count as the unit's.
static void testSendRules() {
  AcProtocol &p = haierProtocol();
  String err;
  cfg.haier_variant = 1;
  fromAc.clear();
  sent.clear();
  p.begin();
  canSend = false;
  ClimateCommand c;
  c.mode = CL_COOL;
  expect(!p.apply(c, err) && !strcmp(err.c_str(), "no TX pin"), "command refused without TX");
  expect(!p.startSelfClean(err) && !strcmp(err.c_str(), "no TX pin"), "self clean refused without TX");
  later(20000);
  expect(sent.empty(), "nothing written without TX");
  canSend = true;

  run();
  expect(!sent.empty(), "version request once TX is there");
  fromAc = sent;
  sent.clear();
  run();
  expect(!p.frameSeen() && !p.linkUp() && p.matchCount() == 0, "the echo is not the unit");
  p.end();
  cfg.haier_variant = 0;
}

// The display of smartAir2: SA_STATUS with flags byte 19 = 0x10 (display bit 0x20 clear, smartair2_climate.cpp:382),
// frame from the oracle.
static void testSmartair2Display() {
  static const char *SA_SET_DISPLAY =
      "FF FF 22 00 00 00 00 00 00 01 4D 5F 00 19 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 01 00 10 00 00 00 08 02";
  AcProtocol &p = haierProtocol();
  String err;
  ExtraInfo info;
  cfg.haier_variant = 0;
  fake_ms += 1000;
  fromAc.clear();
  p.begin();
  run();
  answer(INVALID);
  later(2000);
  answer(SA_STATUS);
  sent.clear();
  expect(p.extraInfo("display", info) && info.kind == EX_BOOL, "smartAir2 display described");
  for (const char *k : {"beeper", "fahrenheit", "lock_remote", "vertical_louver", "horizontal_louver"})
    expect(!p.extraInfo(k, info) && !p.applyExtra(k, "on", err), k);
  expect(p.applyExtra("display", "on", err), "display on");
  later(2000);
  expect(sentIs(SA_SET_DISPLAY), "display set frame");
  answer(SA_STATUS_OFF);
  expect(!p.applyExtra("display", "on", err), "no display while off");
  p.end();
}

// The hOn settings display, airflow positions, fahrenheit, lock_remote and beeper, each as one change to HON_STATUS.
// Frames from the oracle: control byte 4 bits 0x02 display and 0x20 Fahrenheit, byte 5 bits 0x40 remote lock and 0x80
// no beep, byte 1 vertical and byte 7 horizontal airflow (hon_packet.h:67-96).
static void testHonSettings() {
  struct Change {
    const char *key, *value, *frame;
  };
  static const Change CHANGES[] = {
      {"display", "off", "FF FF 14 40 00 00 00 00 00 01 60 01 06 06 25 00 00 81 00 00 00 00 68 A3 95"},
      {"vertical_louver", "8", "FF FF 14 40 00 00 00 00 00 01 60 01 06 08 25 00 02 81 00 00 00 00 6C 21 D8"},
      {"horizontal_louver", "4", "FF FF 14 40 00 00 00 00 00 01 60 01 06 06 25 00 02 81 00 04 00 00 6E 80 D5"},
      {"fahrenheit", "on", "FF FF 14 40 00 00 00 00 00 01 60 01 06 06 25 00 22 81 00 00 00 00 8A 21 93"},
      {"lock_remote", "on", "FF FF 14 40 00 00 00 00 00 01 60 01 06 06 25 00 02 C1 00 00 00 00 AA 8E 95"},
  };
  static const char *HON_SET_BEEP =
      "FF FF 14 40 00 00 00 00 00 01 60 01 06 06 25 00 00 01 00 00 00 00 E8 7D 94";
  AcProtocol &p = haierProtocol();
  String err;
  ExtraInfo info;
  cfg.haier_variant = 1;
  fake_ms += 1000;
  fromAc.clear();
  p.begin();
  run();
  answer(VER_RESP);
  later(2000);
  answer(ID_RESP);
  later(2000);
  answer(HON_STATUS);
  sent.clear();
  for (const char *k : {"display", "beeper", "fahrenheit", "lock_remote"})
    expect(p.extraInfo(k, info) && info.kind == EX_BOOL && info.available, k);
  for (const char *k : {"vertical_louver", "horizontal_louver"}) {
    expect(p.extraInfo(k, info) && info.kind == EX_CHOICE && info.options && info.labels, k);
    if (!info.options) continue;
    for (size_t i = 0; info.options[i]; i++) expect(p.applyExtra(k, info.options[i], err), info.options[i]);
    expect(!p.applyExtra(k, "12", err) && !p.applyExtra(k, "9", err), "value outside the positions");
    p.applyExtra(k, !strcmp(k, "vertical_louver") ? "6" : "0", err);  // back to what the unit holds
  }
  for (const Change &c : CHANGES) {
    later(2000);
    answer(HON_STATUS);
    sent.clear();
    expect(p.applyExtra(c.key, c.value, err), c.key);
    later(2000);
    expect(sentIs(c.frame), c.key);
    answer(HON_STATUS);
  }
  later(2000);
  answer(HON_STATUS);
  sent.clear();
  expect(p.applyExtra("beeper", "on", err) && p.applyExtra("display", "off", err), "beeper with a change");
  later(2000);
  expect(sentIs(HON_SET_BEEP), "set frame asks for the beep");
  expect(p.applyExtra("beeper", "off", err), "beeper off");
  answer(HON_STATUS);

  ClimateCommand c;
  c.swing = CS_BOTH;
  expect(p.apply(c, err), "swing both");
  expect(!p.applyExtra("vertical_louver", "8", err) && !p.applyExtra("horizontal_louver", "4", err),
         "no position while swinging");
  p.end();
}

static bool reports(const char *lastError) {
  String ex;
  haierProtocol().extrasJson(ex);
  return strstr(ex.c_str(), (std::string("\"last_error\":\"") + lastError + "\"").c_str()) != nullptr;
}

// What a later command replaces or makes pointless is reported as last_error when the frame is made.
static void testDropped() {
  AcProtocol &p = haierProtocol();
  String err, ex;
  ClimateCommand off, swing, fanMode, autoFan;
  off.mode = CL_OFF;
  swing.swing = CS_VERTICAL;
  fanMode.mode = CL_FAN;
  autoFan.fan = CF_AUTO;
  struct Case {
    const char *first, *value, *second, *secondValue;  // second nullptr: the climate command
    const ClimateCommand *then;
    const char *error;
  };
  // A later command that replaces a waiting setting names it in replaced_keys and leaves no text.
  const Case CASES[] = {
      {"display", "off", "power", "off", nullptr, "replaced: display by power off"},
      {"display", "off", nullptr, nullptr, &off, "replaced: display by mode off"},
      {"vertical_louver", "8", nullptr, nullptr, &swing, "replaced: louver by swing"},
      {"turbo", "on", "sleep", "on", nullptr, "replaced: turbo by sleep"},
      {"quiet", "on", "power", "off", nullptr, "replaced: quiet by power off"},
  };
  const uint32_t KEYS[] = {keyBit(AK_DISPLAY), keyBit(AK_DISPLAY), keyBit(AK_VERTICAL_LOUVER), keyBit(AK_TURBO),
                           keyBit(AK_QUIET)};
  for (size_t i = 0; i < sizeof(CASES) / sizeof(CASES[0]); i++) {
    const Case &c = CASES[i];
    startHon();
    expect(p.applyExtra(c.first, c.value, err), c.error);
    if (c.second) expect(p.applyExtra(c.second, c.secondValue, err), c.error);
    else expect(p.apply(*c.then, err), c.error);
    expect(p.applyExtra("beeper", "off", err), "a later command of the same request");
    later(2000);
    p.extrasJson(ex);
    expect(p.replacedKeys() == KEYS[i] && !strstr(ex.c_str(), "last_error"), c.error);
    p.end();
  }
  startHon();
  expect(p.apply(autoFan, err) && p.apply(fanMode, err), "auto fan, then fan mode");
  later(2000);
  p.extrasJson(ex);
  expect(p.replacedKeys() == keyBit(AK_FAN) && !strstr(ex.c_str(), "last_error"), "auto fan replaced");
  p.end();
  startHon();
  expect(p.applyExtra("turbo", "on", err) && p.applyExtra("turbo", "on", err), "turbo twice");
  later(2000);
  p.extrasJson(ex);
  expect(!strstr(ex.c_str(), "last_error"), "the same setting again is no loss");

  ExtraInfo info;
  for (const char *k : {"fahrenheit", "lock_remote"}) expect(p.extraInfo(k, info) && info.help, k);
  expect(p.extraInfo("display", info) && !info.help, "no help for display");
  const std::string j = apiCapabilitiesJson(&p, apiExtras(ex.c_str()));
  expect(j.find("\"help\":\"Not tried on hardware") != std::string::npos, "help in the capabilities");
  expect(j.size() + 128 <= API_CAPABILITIES_RESERVE, "the capabilities fit the reserve");
  printf("  haier capabilities: %u bytes\n", static_cast<unsigned>(j.size()));
  p.end();
}

// busy() and failedKeys() of this module.
static void testCommandKeys() {
  AcProtocol &p = haierProtocol();
  String err;
  ClimateCommand heat, off, fanMode, autoFan, turbo, quiet;
  heat.mode = CL_HEAT;
  off.mode = CL_OFF;
  fanMode.mode = CL_FAN;
  autoFan.fan = CF_AUTO;
  turbo.fan = CF_TURBO;
  quiet.fan = CF_QUIET;

  startHon();
  expect(!p.busy() && p.failedKeys() == 0, "keys: nothing at the start");
  expect(p.apply(heat, err) && p.busy(), "keys: queued is busy");
  later(2000);
  expect(p.busy(), "keys: on the wire is busy");
  answer(HON_STATUS);
  expect(!p.busy() && p.failedKeys() == 0, "keys: finished by the status");

  startHon();
  expect(p.apply(heat, err), "keys: invalid");
  later(2000);
  answer(INVALID);
  expect(!p.busy() && p.failedKeys() == keyBit(AK_MODE), "keys: refused by the unit");
  expect(p.applyExtra("power", "on", err) && p.failedKeys() == 0, "keys: power and mode are one setting");
  p.end();

  startHon();
  expect(p.apply(heat, err), "keys: unanswered");
  for (int i = 0; i < 40; i++) later(500);
  expect(!p.busy() && p.failedKeys() == keyBit(AK_MODE), "keys: unanswered set");
  p.end();

  startHon();
  expect(p.apply(autoFan, err) && p.apply(fanMode, err) && p.failedKeys() == keyBit(AK_FAN), "keys: auto fan dropped");
  p.end();

  startHon();
  expect(p.apply(turbo, err) && p.apply(quiet, err) && p.failedKeys() == 0,
         "keys: a newer fan command takes the older one's place");
  p.end();

  startHon();
  expect(p.apply(turbo, err) && p.applyExtra("sleep", "on", err) &&
             p.failedKeys() == (keyBit(AK_TURBO) | keyBit(AK_FAN)), "keys: turbo as the fan speed, replaced by sleep");
  p.end();

  startHon();
  expect(p.applyExtra("display", "on", err) && p.apply(off, err), "keys: display, off");
  later(2000);
  expect(p.failedKeys() == keyBit(AK_DISPLAY), "keys: left out of the frame");
  p.end();

  startHon();
  expect(p.apply(heat, err), "keys: pause");
  p.setPaused(true);
  expect(!p.busy() && p.failedKeys() == keyBit(AK_MODE), "keys: dropped by the pause");
  p.setPaused(false);
  p.end();
}

// Round 16 review V4, V7 and V8.
static void testCommandReview() {
  AcProtocol &p = haierProtocol();
  String err;
  ClimateCommand heat, dry, turbo, quiet;
  heat.mode = CL_HEAT;
  dry.mode = CL_DRY;
  turbo.fan = CF_TURBO;
  quiet.fan = CF_QUIET;

  // One fan command replaces the other: neither the fan nor a flag no client named fails.
  startHon();
  expect(p.apply(turbo, err) && p.apply(quiet, err) && p.failedKeys() == 0, "review: fan turbo, then fan quiet");
  expect(p.apply(turbo, err) && p.failedKeys() == 0, "review: and back");
  p.end();
  // A switch's flag replaced by a fan command was named by a client.
  startHon();
  expect(p.applyExtra("turbo", "on", err) && p.apply(quiet, err) && p.failedKeys() == keyBit(AK_TURBO),
         "review: switch turbo, then fan quiet");
  p.end();

  // A power command on the wire that fails while a mode waits: the mode stands for both.
  for (int invalid = 0; invalid < 2; invalid++) {
    startHonOff();
    expect(p.applyExtra("power", "on", err), "review: power");
    later(2000);
    expect(p.busy() && p.apply(heat, err), "review: a mode behind it");
    if (invalid) answer(INVALID);
    else for (int i = 0; i < 6; i++) later(500);
    expect(!(p.failedKeys() & keyBit(AK_POWER)), "review: power is not failed while the mode waits");
    p.end();
  }

  // Round 17 review W1: a module stopped with its set command on the wire lists it.
  startHon();
  expect(p.apply(heat, err), "review: heat");
  later(2000);
  expect(p.busy() && p.failedKeys() == 0, "review: the set command is on the wire");
  p.end();
  expect(p.failedKeys() == keyBit(AK_MODE), "review: stopped with the set command on the wire");

  // Numbers: the frame's commands finish with its answer while newer ones wait.
  startHon();
  CommandSeq q;
  q.start(200);
  auto post = [&]() {
    const uint16_t n = q.take();
    p.numbered(n);
    q.poll(&p);
    return n;
  };
  expect(p.apply(heat, err), "stream: heat");
  uint16_t before = post();
  later(2000);
  for (int i = 0; i < 3; i++) {
    // Neither is what the status (cool) shows, so that each makes a frame.
    expect(p.apply(i % 2 ? heat : dry, err), "stream: the next one while a frame is out");
    const uint16_t after = post();
    expect(q.done != before, "stream: not finished before its answer");
    answer(HON_STATUS);
    q.poll(&p);
    expect(p.busy() && q.done == before, "stream: finished while the next is queued");
    before = after;
    later(2000);
  }
  answer(HON_STATUS);
  q.poll(&p);
  expect(!p.busy() && q.done == before, "stream: the last");
  p.end();
}

// Round 19 review Y2: a turbo or quiet field that leaves the fan command's flag as it is does not take the name "fan"
// from that flag's failure.
static void testFanBesideSwitch() {
  AcProtocol &p = haierProtocol();
  String err;
  ClimateCommand off, turbo, quiet;
  off.mode = CL_OFF;
  turbo.fan = CF_TURBO;
  quiet.fan = CF_QUIET;
  const uint32_t turboAndFan = keyBit(AK_TURBO) | keyBit(AK_FAN);

  startHon();
  expect(p.apply(turbo, err) && p.applyExtra("turbo", "on", err) && p.applyExtra("sleep", "on", err) &&
             p.failedKeys() == turboAndFan, "beside: the fan's switch repeated, replaced by sleep");
  p.end();
  startHon();
  expect(p.apply(quiet, err) && p.applyExtra("quiet", "on", err) && p.applyExtra("sleep", "on", err) &&
             p.failedKeys() == (keyBit(AK_QUIET) | keyBit(AK_FAN)), "beside: the same for quiet");
  p.end();
  startHon();
  expect(p.apply(turbo, err) && p.applyExtra("quiet", "off", err) && p.applyExtra("sleep", "on", err) &&
             p.failedKeys() == turboAndFan, "beside: the other switch off, replaced by sleep");
  p.end();
  startHon();
  expect(p.apply(turbo, err) && p.applyExtra("turbo", "on", err) && p.apply(off, err), "beside: then off");
  later(2000);
  expect(p.failedKeys() == turboAndFan, "beside: left out of the frame");
  p.end();
  // The other switch takes the flag's place: the fan failed, and a later drop is the switch's alone.
  startHon();
  expect(p.apply(turbo, err) && p.applyExtra("quiet", "on", err) && p.failedKeys() == turboAndFan &&
             p.applyExtra("sleep", "on", err) && p.failedKeys() == (turboAndFan | keyBit(AK_QUIET)),
         "beside: the other switch on");
  p.end();
  // Switched off by its own field: nothing is left of the fan's flag to fail.
  startHon();
  expect(p.apply(turbo, err) && p.applyExtra("turbo", "off", err) && p.applyExtra("sleep", "on", err) &&
             p.failedKeys() == keyBit(AK_FAN) && p.replacedKeys() == keyBit(AK_FAN), "beside: the fan's switch off");
  p.end();
  // A flag a switch field named stays named when a newer fan command replaces it, in either order of the two.
  startHon();
  expect(p.apply(turbo, err) && p.applyExtra("turbo", "on", err) && p.apply(quiet, err) &&
             p.failedKeys() == keyBit(AK_TURBO), "beside: fan and switch, then fan quiet");
  p.end();
  startHon();
  expect(p.applyExtra("turbo", "on", err) && p.apply(turbo, err) && p.apply(quiet, err) &&
             p.failedKeys() == keyBit(AK_TURBO), "beside: switch and fan, then fan quiet");
  p.end();
  // Round 20 review Z1: a plain fan speed replaces a switch's waiting "on" and lists it; a flag that only a fan speed
  // set, or that was switched off again, is not listed.
  ClimateCommand low;
  low.fan = CF_LOW;
  for (const char *flag : {"turbo", "quiet"}) {
    const uint32_t bit = keyBit(flag[0] == 't' ? AK_TURBO : AK_QUIET);
    startHon();
    expect(p.applyExtra(flag, "on", err) && p.apply(low, err) && p.failedKeys() == bit, "replaced: switch, fan low");
    later(2000);
    String extras;
    p.extrasJson(extras);
    expect(!strstr(extras.c_str(), "last_error") && p.replacedKeys() == bit, "replaced: no last_error");
    p.end();
  }
  startHon();
  expect(p.apply(turbo, err) && p.applyExtra("turbo", "on", err) && p.apply(low, err) &&
             p.failedKeys() == keyBit(AK_TURBO), "replaced: fan and switch, fan low");
  p.end();
  startHon();
  expect(p.apply(turbo, err) && p.apply(low, err) && p.failedKeys() == 0, "replaced: fan turbo, fan low");
  p.end();
  startHon();
  expect(p.applyExtra("turbo", "on", err) && p.applyExtra("turbo", "off", err) && p.apply(low, err) &&
             p.failedKeys() == 0 && p.replacedKeys() == 0, "replaced: switch on, off, fan low");
  p.end();
  // The name goes with that flag only: a later fan flag of its own is replaced without a failure.
  startHon();
  expect(p.applyExtra("turbo", "on", err) && p.apply(quiet, err) && p.apply(turbo, err) && p.apply(quiet, err) &&
             p.failedKeys() == keyBit(AK_TURBO), "beside: fan flags after a switch");
  p.end();
}

// Every place where one setting turns another off (inventory
// H1..H11, C2). The frame of the commands has to be the frame of the commands that stand, and the others are named.
struct Cmd {
  const char *key, *value;
};
static bool give(const Cmd &c) {
  AcProtocol &p = haierProtocol();
  String err;
  ClimateCommand n;
  const std::string k = c.key, v = c.value;
  if (k == "mode") n.mode = v == "off" ? CL_OFF : v == "cool" ? CL_COOL : v == "heat" ? CL_HEAT : CL_FAN;
  else if (k == "fan")
    n.fan = v == "auto" ? CF_AUTO : v == "medium" ? CF_MEDIUM : v == "turbo" ? CF_TURBO : CF_QUIET;
  else if (k == "swing") n.swing = v == "vertical" ? CS_VERTICAL : v == "horizontal" ? CS_HORIZONTAL : CS_BOTH;
  else return p.applyExtra(c.key, c.value, err);
  return p.apply(n, err);
}
// The frame sent for cmds by a module whose unit is on and heating (SA_HEAT_ST, HON_SET_HEAT_ST).
static std::vector<uint8_t> frameFor(bool hon, const std::vector<Cmd> &cmds, const char *what,
                                     const char *status = nullptr) {
  AcProtocol &p = haierProtocol();
  p.end();
  if (hon) {
    startHon();
  } else {
    cfg.haier_variant = 0;
    fake_ms += 1000;
    fromAc.clear();
    p.begin();
    run();
    answer(INVALID);
    later(2000);
  }
  later(10000);
  answer(status ? status : hon ? HON_SET_HEAT_ST : SA_HEAT_ST);
  sent.clear();
  for (const Cmd &c : cmds) expect(give(c), what);
  later(2000);
  std::vector<uint8_t> f = sent;
  sent.clear();
  return f;
}
static void testExclusions() {
  AcProtocol &p = haierProtocol();
  const uint32_t turbo = keyBit(AK_TURBO), quiet = keyBit(AK_QUIET), sleep = keyBit(AK_SLEEP), fan = keyBit(AK_FAN),
                 tenC = keyBit(AK_HEAT_10C), power = keyBit(AK_POWER), display = keyBit(AK_DISPLAY),
                 vertical = keyBit(AK_VERTICAL_LOUVER), horizontal = keyBit(AK_HORIZONTAL_LOUVER);
  struct Case {
    const char *what;
    std::vector<Cmd> cmds, stand;
    uint32_t gone;
    int variants;  // 1 smartAir2, 2 hOn, 3 both
  };
  const std::vector<Case> cases = {
      {"H1 mode after power off", {{"power", "off"}, {"mode", "cool"}}, {{"mode", "cool"}}, power, 3},
      {"H2 fan speed, turbo", {{"fan", "medium"}, {"turbo", "on"}}, {{"turbo", "on"}}, fan, 3},
      {"H2 fan speed, quiet", {{"fan", "medium"}, {"quiet", "on"}}, {{"quiet", "on"}}, fan, 3},
      {"H2 sleep, turbo", {{"sleep", "on"}, {"turbo", "on"}}, {{"turbo", "on"}}, sleep, 2},
      {"H2 heat_10c, turbo", {{"heat_10c", "on"}, {"turbo", "on"}}, {{"turbo", "on"}}, tenC, 3},
      {"H2 turbo, quiet", {{"turbo", "on"}, {"quiet", "on"}}, {{"quiet", "on"}}, turbo, 3},
      {"H2 fan turbo, quiet", {{"fan", "turbo"}, {"quiet", "on"}}, {{"quiet", "on"}}, turbo | fan, 3},
      {"H3 turbo, sleep", {{"turbo", "on"}, {"sleep", "on"}}, {{"sleep", "on"}}, turbo, 2},
      {"H3 sleep, heat_10c", {{"sleep", "on"}, {"heat_10c", "on"}}, {{"heat_10c", "on"}}, sleep, 2},
      {"H4 turbo, fan speed", {{"turbo", "on"}, {"fan", "medium"}}, {{"fan", "medium"}}, turbo, 3},
      {"H4 quiet, fan speed", {{"quiet", "on"}, {"fan", "medium"}}, {{"fan", "medium"}}, quiet, 3},
      {"H5 auto fan, fan mode", {{"fan", "auto"}, {"mode", "fan_only"}}, {{"mode", "fan_only"}}, fan, 3},
      {"H6 power off after mode", {{"mode", "cool"}, {"power", "off"}}, {{"power", "off"}}, keyBit(AK_MODE), 3},
      {"H7 heat_10c, cool", {{"heat_10c", "on"}, {"mode", "cool"}}, {{"mode", "cool"}}, tenC, 3},
      {"H9 turbo, off", {{"turbo", "on"}, {"mode", "off"}}, {{"mode", "off"}}, turbo, 3},
      {"H9 sleep, power off", {{"sleep", "on"}, {"power", "off"}}, {{"power", "off"}}, sleep, 2},
      {"H9 display, off", {{"display", "off"}, {"mode", "off"}}, {{"mode", "off"}}, display, 3},
      {"H10 turbo, fan mode", {{"turbo", "on"}, {"mode", "fan_only"}}, {{"mode", "fan_only"}}, turbo, 2},
      {"H10 quiet, fan mode", {{"quiet", "on"}, {"mode", "fan_only"}}, {{"mode", "fan_only"}}, quiet, 2},
      {"H11 vertical louver, swing", {{"vertical_louver", "8"}, {"swing", "vertical"}}, {{"swing", "vertical"}},
       vertical, 2},
      {"H11 horizontal louver, swing", {{"horizontal_louver", "3"}, {"swing", "horizontal"}},
       {{"swing", "horizontal"}}, horizontal, 2},
      {"Q1 turbo on, fan turbo, fan speed", {{"turbo", "on"}, {"fan", "turbo"}, {"fan", "medium"}},
       {{"fan", "medium"}}, turbo, 3},
      {"Q1 quiet on, fan quiet, fan speed", {{"quiet", "on"}, {"fan", "quiet"}, {"fan", "medium"}},
       {{"fan", "medium"}}, quiet, 3},
      {"Q5 turbo, fan speed, turbo", {{"turbo", "on"}, {"fan", "medium"}, {"turbo", "on"}}, {{"turbo", "on"}}, fan, 3},
  };
  for (const Case &c : cases) {
    for (int hon = 0; hon < 2; hon++) {
      if (!(c.variants & (1 << hon))) continue;
      // A louver position is taken only while its swing is off (H11: HON_STATUS).
      const char *status = c.what[0] == 'H' && c.what[1] == '1' && c.what[2] == '1' ? HON_STATUS : nullptr;
      const std::vector<uint8_t> want = frameFor(hon, c.stand, c.what, status);
      const std::vector<uint8_t> got = frameFor(hon, c.cmds, c.what, status);
      if (got != want || p.failedKeys() != c.gone || p.replacedKeys() != c.gone) {
        printf("%s [%d] failed %X replaced %X\n got", c.what, hon, unsigned(p.failedKeys()), unsigned(p.replacedKeys()));
        for (auto b : got) printf(" %02X", b);
        printf("\nwant");
        for (auto b : want) printf(" %02X", b);
        printf("\n");
      }
      expect(got == want, c.what);
      expect(p.failedKeys() == c.gone && p.replacedKeys() == c.gone, c.what);
      String x;
      p.extrasJson(x);
      expect(!strstr(x.c_str(), "last_error"), c.what);
    }
  }
  // The mode that was asked again after the power switch had dropped it leaves no text behind (Q5).
  frameFor(true, {{"mode", "cool"}, {"power", "off"}, {"mode", "cool"}}, "mode, power off, mode");
  String x;
  p.extrasJson(x);
  expect(!strstr(x.c_str(), "last_error") && p.replacedKeys() == power, "mode asked again");
  // smartAir2 keeps turbo in fan mode: nothing is named.
  const std::vector<uint8_t> f = frameFor(false, {{"turbo", "on"}, {"mode", "fan_only"}}, "smartAir2 turbo, fan mode");
  expect(!f.empty() && p.failedKeys() == 0 && p.replacedKeys() == 0, "smartAir2 turbo in fan mode");
  // A newer command of the setting ends the name.
  frameFor(true, {{"turbo", "on"}, {"fan", "medium"}}, "turbo, fan speed");
  expect(p.replacedKeys() == turbo && give({"turbo", "on"}) && p.replacedKeys() == 0, "a newer command clears it");
  // What only the remote's doing keeps out of the frame is not a replacement.
  frameFor(true, {}, "nothing");
  expect(give({"display", "off"}), "display");
  answer(HON_STATUS_OFF);
  later(2000);
  expect(p.failedKeys() == display && p.replacedKeys() == 0, "left out after the remote switched off, not replaced");
  p.end();
}

// ---- The command sequence test (pairs.h).
static bool giveItem(const PairItem &c) {
  AcProtocol &p = haierProtocol();
  String err;
  ClimateCommand n;
  const std::string &k = c.key, &v = c.value;
  if (k == "selfclean") return p.startSelfClean(err);
  if (k == "mode")
    n.mode = v == "off" ? CL_OFF : v == "auto" ? CL_AUTO : v == "cool" ? CL_COOL : v == "dry" ? CL_DRY
             : v == "heat" ? CL_HEAT : CL_FAN;
  else if (k == "fan")
    n.fan = v == "auto" ? CF_AUTO : v == "low" ? CF_LOW : v == "medium" ? CF_MEDIUM : v == "high" ? CF_HIGH
            : v == "turbo" ? CF_TURBO : CF_QUIET;
  else if (k == "swing") n.swing = v == "off" ? CS_OFF : v == "vertical" ? CS_VERTICAL : v == "horizontal" ? CS_HORIZONTAL : CS_BOTH;
  else if (k == "target") n.target = static_cast<float>(atof(v.c_str()));
  else return p.applyExtra(c.key.c_str(), c.value.c_str(), err);
  return p.apply(n, err);
}
// Whether the unit's settings s hold the value of c.
static bool holds(const HaierSettings &s, const PairItem &c) {
  const std::string &k = c.key, &v = c.value;
  if (k == "mode") {
    if (v == "off") return !s.power;
    const int m = v == "auto" ? CL_AUTO : v == "cool" ? CL_COOL : v == "dry" ? CL_DRY : v == "heat" ? CL_HEAT : CL_FAN;
    return s.power && s.mode == m;
  }
  if (k == "power") return s.power == (v == "on");
  if (k == "fan") {
    if (v == "turbo") return s.turbo;
    if (v == "quiet") return s.quiet;
    const int f = v == "auto" ? CF_AUTO : v == "low" ? CF_LOW : v == "medium" ? CF_MEDIUM : CF_HIGH;
    return !s.turbo && !s.quiet && s.fan == f;
  }
  if (k == "swing")
    return s.swing == (v == "off" ? CS_OFF : v == "vertical" ? CS_VERTICAL : v == "horizontal" ? CS_HORIZONTAL : CS_BOTH);
  if (k == "target") return s.target == static_cast<float>(atof(v.c_str()));
  if (k == "vertical_louver") return s.vaneV == atoi(v.c_str());
  if (k == "horizontal_louver") return s.vaneH == atoi(v.c_str());
  if (k == "display" && !s.power) return false;  // an off unit reports it as on whatever was chosen
  const bool on = k == "turbo" ? s.turbo : k == "quiet" ? s.quiet : k == "sleep" ? s.sleep : k == "health" ? s.health
                  : k == "heat_10c" ? s.tenC : k == "display" ? s.display : k == "fahrenheit" ? s.fahrenheit
                  : s.lockRemote;
  return on == (v == "on");
}
static void testPairs() {
  enum { COOL, FAN, HEAT, OFF, OFF_FAN };
  enum { SA = 1, HON = 2, BOTH = 3 };
  static const struct {
    uint8_t variants;
    PairCase c;
  } CASES[] = {
      // H1: a mode replaces a waiting power command.
      {BOTH, {COOL, "power=off mode=cool", "power", "power"}},
      {BOTH, {COOL, "power=on mode=off", "power", "power"}},
      // H6: a power switch drops a waiting mode that says the opposite.
      {BOTH, {COOL, "mode=off power=on", "mode", "mode"}},
      {HON, {COOL, "mode=cool power=off", "mode", "mode"}},
      {HON, {COOL, "mode=cool power=on", "", ""}},
      // H2: turbo and quiet, as fan value or switch, end the fan byte and the other three.
      {BOTH, {COOL, "turbo=on quiet=on", "turbo", "turbo"}},
      {HON, {COOL, "quiet=on turbo=on", "quiet", "quiet"}},
      {HON, {COOL, "fan=turbo quiet=on", "fan turbo", "fan turbo"}},
      {HON, {COOL, "quiet=on fan=turbo", "quiet", "quiet"}},
      {BOTH, {COOL, "fan=low turbo=on", "fan", "fan"}},
      {HON, {COOL, "fan=turbo fan=quiet", "", ""}},
      // H3: sleep on and heat_10c on drop the other three.
      {HON, {COOL, "sleep=on turbo=on", "sleep", "sleep"}},
      {HON, {COOL, "turbo=on sleep=on", "turbo", "turbo"}},
      {HON, {HEAT, "sleep=on heat_10c=on", "sleep", "sleep"}},
      {HON, {HEAT, "heat_10c=on sleep=on", "heat_10c", "heat_10c"}},
      // H4: a fan speed ends turbo and quiet.
      {BOTH, {COOL, "turbo=on fan=low", "turbo", "turbo"}},
      {HON, {COOL, "quiet=on fan=high", "quiet", "quiet"}},
      {HON, {COOL, "fan=high quiet=on", "fan", "fan"}},
      {HON, {COOL, "turbo=off fan=low", "", ""}},
      // H5: no auto fan in fan mode.
      {BOTH, {COOL, "fan=auto mode=fan", "fan", "fan"}},
      {BOTH, {COOL, "mode=fan fan=auto", nullptr, nullptr}},
      {HON, {FAN, "fan=auto mode=cool", nullptr, "fan=auto"}},
      {HON, {FAN, "mode=cool fan=auto", "", ""}},
      // H7: a mode other than heat ends 10 C heat.
      {BOTH, {HEAT, "heat_10c=on mode=cool", "heat_10c", "heat_10c"}},
      {HON, {HEAT, "mode=cool heat_10c=on", nullptr, nullptr}},
      {HON, {COOL, "mode=heat heat_10c=on", "", ""}},
      // H8: turbo, quiet and sleep end 10 C heat.
      {BOTH, {HEAT, "heat_10c=on turbo=on", "heat_10c", "heat_10c"}},
      {BOTH, {HEAT, "turbo=on heat_10c=on", "turbo", "turbo"}},
      // H9: an off unit has no turbo, quiet, sleep or display.
      {BOTH, {COOL, "turbo=on mode=off", "turbo", "turbo"}},
      {BOTH, {COOL, "mode=off turbo=on", nullptr, nullptr}},
      {HON, {COOL, "sleep=on power=off", "sleep", "sleep"}},
      {HON, {COOL, "quiet=on mode=off", "quiet", "quiet"}},
      {HON, {COOL, "fan=turbo mode=off", "fan turbo", "fan turbo"}},
      {BOTH, {COOL, "display=on power=off", "display", "display"}},
      {BOTH, {COOL, "power=off display=on", nullptr, nullptr}},
      {HON, {COOL, "display=off mode=off", "display", "display"}},
      {HON, {COOL, "health=off mode=off", "", ""}},
      {HON, {COOL, "lock_remote=off mode=off", "", ""}},
      // H10: hOn has no turbo or quiet in fan mode; smartAir2 has.
      {HON, {COOL, "turbo=on mode=fan", "turbo", "turbo"}},
      {SA, {COOL, "turbo=on mode=fan", "", ""}},
      {HON, {COOL, "mode=fan turbo=on", nullptr, nullptr}},
      {SA, {COOL, "mode=fan turbo=on", "", ""}},
      // H11: a louver position needs the swing of its direction off.
      {HON, {COOL, "vertical_louver=2 swing=vertical", "vertical_louver", "vertical_louver"}},
      {HON, {COOL, "swing=vertical vertical_louver=2", nullptr, nullptr}},
      {HON, {COOL, "horizontal_louver=3 swing=horizontal", "horizontal_louver", "horizontal_louver"}},
      {HON, {COOL, "swing=horizontal horizontal_louver=3", nullptr, nullptr}},
      {HON, {COOL, "vertical_louver=2 swing=horizontal", "", ""}},
      // C17: a command takes the place of a waiting self clean; it is told by the outcome, not by a key.
      {HON, {OFF, "selfclean=now power=on", "", ""}},
      {HON, {OFF, "selfclean=now mode=cool", "", ""}},
      {HON, {OFF, "mode=cool selfclean=now", nullptr, nullptr}},
      // c2f4dae, first fault: the switch of the flag a queued fan value asked for is turned on again.
      {BOTH, {COOL, "fan=turbo turbo=off", "fan", "fan"}},
      {BOTH, {COOL, "fan=turbo turbo=off turbo=on", "", ""}},
      {HON, {COOL, "fan=quiet quiet=off quiet=on", "", ""}},
      {HON, {COOL, "fan=turbo quiet=off", "", ""}},
      // c2f4dae, second fault: power on with no mode queued comes back in the unit's mode, here fan.
      {BOTH, {OFF_FAN, "fan=auto power=on", "fan", "fan"}},
      {HON, {OFF_FAN, "power=on fan=auto", nullptr, nullptr}},
      {HON, {OFF, "power=on turbo=on", "", ""}},
      {HON, {OFF, "turbo=on power=on", nullptr, "turbo=on"}},
      // Own values taken back, three commands and fan first.
      {HON, {COOL, "turbo=on turbo=off", "", ""}},
      {HON, {COOL, "turbo=on fan=turbo fan=low", "turbo", "turbo"}},
      {HON, {COOL, "fan=turbo turbo=on fan=low", "turbo", "turbo"}},
      {HON, {COOL, "fan=turbo fan=low", "", ""}},
      {HON, {COOL, "turbo=on fan=low turbo=on", "fan", "fan"}},
      {HON, {COOL, "fan=quiet mode=off power=on", "mode fan quiet", "mode fan quiet"}},
  };
  int runs = 0, broken = 0;
  for (int hon = 0; hon < 2; hon++) {
    // The captured status, decoded; each state is the control bytes the module's own encoder makes from it.
    HaierReceiver r;
    for (uint8_t b : hx(hon ? HON_STATUS : SA_STATUS)) r.push(b);
    const size_t dn = r.data()[HAIER_OFS_LEN] - HAIER_MIN_LEN;
    const std::vector<uint8_t> captured(r.data() + HAIER_OFS_DATA, r.data() + HAIER_OFS_DATA + dn);
    HaierSettings base;
    uint8_t ctl[HAIER_CTL_MAX];
    HaierVanes vanes = {HAIER_VANE_V_CENTER, HAIER_VANE_H_CENTER};
    expect(haierDecodeStatus(hon, captured.data(), dn, base, ctl, vanes), "pairs: captured status");
    const size_t ctlLen = hon ? HAIER_HON_CTL : HAIER_SMARTAIR2_CTL;
    const struct { const char *name; int8_t mode; bool power; } STATES[] = {
        {"cool", CL_COOL, true}, {"fan", CL_FAN, true}, {"heat", CL_HEAT, true}, {"off", CL_COOL, false},
        {"off in fan mode", CL_FAN, false}};
    for (const auto &cs : CASES) {
      if (!(cs.variants & (hon ? HON : SA))) continue;
      const auto &st = STATES[cs.c.state];
      HaierSettings want = base;
      want.mode = st.mode;
      want.power = st.power;
      want.swing = CS_OFF;
      want.fan = CF_MEDIUM;
      std::vector<uint8_t> data = captured;
      haierEncodeControl(hon, base, want, vanes, data.data() + 2);
      uint8_t frame[HAIER_WIRE_MAX];
      const std::vector<uint8_t> status(frame, frame + haierBuild(HAIER_T_STATUS, data.data(), dn, hon, frame));
      const std::string name = std::string(hon ? "hOn " : "smartAir2 ") + st.name;
      runs++;
      broken += pairCheck(name.c_str(), cs.c, true, [&](const PairSeq &s) {
        AcProtocol &p = haierProtocol();
        PairOutcome o;
        p.end();
        cfg.haier_variant = hon;
        fake_ms += 1000;
        fromAc.clear();
        p.begin();
        run();
        answer(hon ? VER_RESP : INVALID);
        later(2000);
        if (hon) {
          answer(ID_RESP);
          later(2000);
        }
        if (!hon) later(10000);  // hOn asks for its first status once and would start over
        fromAc = status;
        run();
        sent.clear();
        pairGive(o, s, giveItem);
        if (!o.accepted) return o;
        later(2000);
        // What the unit is told: the captured state with the one frame sent for the commands.
        std::vector<uint8_t> told = data;
        HaierReceiver got;
        for (uint8_t b : sent) {
          if (!got.push(b)) continue;
          const uint8_t *d = got.data() + HAIER_OFS_DATA;
          if (d[0] == 0x5D) {
            HaierSettings have, next;
            uint8_t c[HAIER_CTL_MAX];
            HaierVanes v = vanes;
            haierDecodeStatus(hon, told.data(), dn, have, c, v);
            next = have;
            next.power = d[3];
            haierEncodeControl(hon, have, next, v, told.data() + 2);
          } else if (d[0] == 0x4D && (d[1] == 0x02 || d[1] == 0x03)) {
            HaierSettings have, next;
            uint8_t c[HAIER_CTL_MAX];
            HaierVanes v = vanes;
            haierDecodeStatus(hon, told.data(), dn, have, c, v);
            next = have;
            next.power = d[1] == 0x02;
            haierEncodeControl(hon, have, next, v, told.data() + 2);
          } else if (d[0] == 0x60 || (d[0] == 0x4D && d[1] == 0x5F)) {
            memcpy(told.data() + 2, d + 2, ctlLen);
          }
        }
        sent.clear();
        HaierSettings now;
        uint8_t c[HAIER_CTL_MAX];
        HaierVanes v = vanes;
        haierDecodeStatus(hon, told.data(), dn, now, c, v);
        for (const PairItem &i : s) o.carried.push_back(i.bit && holds(now, i));
        // C17: a command takes the place of a self clean that has not gone out.
        if (s[0].key == "selfclean" && p.selfCleanOutcome() != CSEND_REPLACED) o.accepted = false;
        o.failed = p.failedKeys();
        o.replaced = p.replacedKeys();
        return o;
      });
    }
  }
  printf("haier sequences: %d run, %d rules broken\n", runs, broken);
  expect(broken == 0 && runs <= 110, "sequences: every loss is named, within the test budget");
  haierProtocol().end();
}

// A hOn unit's error code is known only while the link to it is up.
static void testErrorKnownWithTheLink() {
  AcProtocol &p = haierProtocol();
  startHon();
  expect(p.linkUp() && p.state().errorKnown, "hOn status: error code known");
  later(16000);
  expect(!p.linkUp() && !p.state().errorKnown, "link lost: error code unknown");
  p.end();
  startHon();
  expect(p.state().errorKnown, "known again with the next status");
  p.end();
  expect(!p.state().errorKnown, "end(): unknown");
}

// An alarm report with this bitmap, as the unit sends it.
static void report(const std::vector<uint8_t> &bitmap) {
  std::vector<uint8_t> data = {0x0F, 0x5A};
  data.insert(data.end(), bitmap.begin(), bitmap.end());
  uint8_t out[HAIER_WIRE_MAX];
  const size_t n = haierBuild(HAIER_T_ALARM, data.data(), data.size(), false, out);
  fromAc.insert(fromAc.end(), out, out + n);
  run();
}

// The code numbers the module holds, as "0,9"; "?" while not known.
static std::string codes() {
  UnitCodes u{};
  if (!haierProtocol().unitCodes(u)) return "no codes";
  if (!u.known) return "?";
  std::string out;
  for (int n = 0; n < 88; n++)
    if (u.bits[n / 8] >> (n % 8) & 1) out += (out.empty() ? "" : ",") + std::to_string(n);
  return out;
}

// smartAir2: the unit codes are the bitmap of its alarm report, which is not confirmed.
static void testUnitCodes() {
  AcProtocol &p = haierProtocol();
  cfg.haier_variant = 0;
  fake_ms += 1000;
  fromAc.clear();
  p.begin();
  run();
  answer(INVALID);
  later(2000);
  answer(SA_STATUS);
  sent.clear();
  expect(codes() == "?", "codes: not known before a report");
  // The test fixture of seromenho/omarchy-aircon, tests/conftest.py:9: six zero bytes.
  answer("FF FF 10 00 00 00 00 00 01 04 0F 5A 00 00 00 00 00 00 7E");
  expect(codes() == "", "codes: a zero bitmap is none");
  report({0, 0, 0, 0, 0, 0x01});
  expect(codes() == "0", "codes: code 0 is bit 0 of the last byte");
  report({0x80, 0, 0, 0, 0x02, 0x30});
  expect(codes() == "4,5,9,47", "codes: one big-endian number");
  expect(sent.empty(), "codes: no confirm for smartAir2");
  expect(!p.state().errorKnown && p.state().error == 0, "codes: never an error code");
  report({});
  expect(codes() == "4,5,9,47", "codes: a report without a bitmap is ignored");
  uint8_t out[HAIER_WIRE_MAX];
  const uint8_t shortData[] = {0x0F};
  for (size_t len = 0; len < 2; len++) {
    const size_t n = haierBuild(HAIER_T_ALARM, shortData, len, false, out);
    fromAc.insert(fromAc.end(), out, out + n);
    run();
    expect(codes() == "4,5,9,47", "codes: data of length 0 and 1 is ignored");
  }
  std::vector<uint8_t> wide(13, 0);
  wide[12] = 0x01;
  report(wide);
  expect(codes() == "0", "codes: more than 11 bytes, all set bits below 88");
  wide[1] = 0x01;  // code 88
  report(wide);
  expect(codes() == "?", "codes: a code that cannot be held makes them unknown");
  report({0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
  expect(codes() == "87", "codes: the highest one held");
  later(16000);
  expect(!p.linkUp() && codes() == "?", "codes: unknown with the link lost");

  p.setListenOnly(true);
  report({0x02});
  expect(codes() == "1", "codes: read while listening only");
  p.setListenOnly(false);
  tplDumpModule(p);

  // A change of the command set runs begin() again.
  p.end();
  startHon();
  expect(codes() == "no codes", "codes: hOn has none");
  answer(ALARM);
  expect(sentIs(CONFIRM_CRC), "codes: hOn still confirms its alarm report");
  p.end();
  cfg.haier_variant = 0;
  p.begin();
  expect(codes() == "?", "codes: cleared by a change of the command set");
  p.end();
}

int main() {
  testFrames();
  testSmartair2();
  testHon();
  testErrorKnownWithTheLink();
  testUnitCodes();
  testSelfClean();
  testCleanStartCommand();
  testSendRules();
  testSmartair2Display();
  testHonSettings();
  testDropped();
  testCommandKeys();
  testCommandReview();
  testFanBesideSwitch();
  testExclusions();
  testPairs();
  printf("haier: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
