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
#include <vector>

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
  const Case CASES[] = {
      {"display", "off", "power", "off", nullptr, "display not sent, unit off"},
      {"display", "off", nullptr, nullptr, &off, "display not sent, unit off"},
      {"vertical_louver", "8", nullptr, nullptr, &swing, "vertical_louver not sent"},
      {"turbo", "on", "sleep", "on", nullptr, "turbo not sent"},
      {"quiet", "on", "power", "off", nullptr, "quiet not sent"},
  };
  for (const Case &c : CASES) {
    startHon();
    expect(p.applyExtra(c.first, c.value, err), c.error);
    if (c.second) expect(p.applyExtra(c.second, c.secondValue, err), c.error);
    else expect(p.apply(*c.then, err), c.error);
    expect(p.applyExtra("beeper", "off", err), "a later command of the same request");
    later(2000);
    expect(reports(c.error), c.error);
    p.end();
  }
  startHon();
  expect(p.apply(autoFan, err) && p.apply(fanMode, err), "auto fan, then fan mode");
  later(2000);
  expect(reports("fan speed not sent"), "auto fan dropped");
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

int main() {
  testFrames();
  testSmartair2();
  testHon();
  testSelfClean();
  testSendRules();
  testSmartair2Display();
  testHonSettings();
  testDropped();
  printf("haier: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
