// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of src/protodetect.cpp with the registry, all four protocol modules and src/bridge.cpp. Time is the
// stub's fake_ms, the UART is a byte queue from the "unit" and a capture of everything written, the TCP bridge client
// is the stub's TcpPeer, and configSave() is counted.
// Frames: the AUX ping captured from the test unit (2026-12-26); the Midea query and status reply are the oracle
// vectors of test_midea.cpp; the Haier probe is the one of test_haier.cpp's source; the TCL status reply is line 10
// of captures/2026-12-15-B-heat-presets.jsonl of Kannix2005/esphome-tcl-ac (MIT license).
// Build and run: sh test/native/run.sh
#include "acaux.h"
#include "acuart.h"
#include "bridge.h"
#include "config.h"
#include "protodetect.h"
#include "proto/proto_aux.h"
#include "proto/proto_haier.h"
#include "proto/proto_midea.h"
#include "proto/proto_tcl.h"
#include "proto/registry.h"
#include <ESP8266WiFi.h>
#include <string>
#include <vector>

uint32_t fake_ms = 1000;
EspStub ESP;
void diagFeed() {}
static void (*onDelay)(uint32_t since) = nullptr;  // called for every millisecond waited, with the time since it was set
void delay(uint32_t ms) {
  static uint32_t waited = 0;
  if (!onDelay) waited = 0;
  while (ms--) {
    fake_ms++;
    if (onDelay) onDelay(++waited);
  }
}
WiFiStub WiFi;
Config cfg;

// ---- stubs: UART, settings storage.
static std::vector<uint8_t> fromAc, sent;
static std::string opened;  // line settings of every UART opening
static int saves = 0;
bool acUartOpen(const LineSettings &l) {
  opened += std::to_string(l.baud) + static_cast<char>(l.parity) + " ";
  fromAc.clear();  // opening the port empties its receive buffer
  return true;
}
bool acUartActive() { return true; }
int acUartAvailable() { return (int)fromAc.size(); }
int acUartRead() { if (fromAc.empty()) return -1; int b = fromAc.front(); fromAc.erase(fromAc.begin()); return b; }
size_t acUartWrite(const uint8_t *b, size_t n) { sent.insert(sent.end(), b, b + n); return n; }
void acUartFlush() {}
static bool canSend = true;  // false: a receive-only wiring
bool acUartCanSend() { return canSend; }
bool configSave() { saves++; return true; }
bool configSaveOwn() { return configSave(); }  // the save the firmware makes by itself (config.h)

static int fails = 0, checks = 0;
static void expect(bool ok, const char *what) { checks++; if (!ok) { fails++; printf("FAIL: %s\n", what); } }
static std::vector<uint8_t> hx(const char *s) {
  std::vector<uint8_t> v; unsigned x; int n;
  while (sscanf(s, " %2x%n", &x, &n) == 1) { v.push_back((uint8_t)x); s += n; }
  return v;
}
static void feed(const std::vector<uint8_t> &v) { fromAc.insert(fromAc.end(), v.begin(), v.end()); }
static void feed(const char *h) { feed(hx(h)); }

// One pass of the main loop: the running module, the detector, the bridge (the order of main.cpp).
static void pass() {
  if (AcProtocol *p = protoActive()) p->loop();
  detectLoop();
  bridgeLoop();
}
// Let ms go by in steps of 10 ms.
static void advance(uint32_t ms) {
  for (uint32_t t = 0; t < ms; t += 10) {
    fake_ms += 10;
    pass();
  }
}

static const char *PING = "BB 00 01 00 00 00 00 00 43 FF";
static const char *MIDEA_QUERY =
    "AA 21 AC 8D 00 00 00 00 00 03 41 81 00 FF 03 FF 00 02 00 00 00 00 00 00 00 00 00 00 00 00 03 00 37 A4";
static const char *MIDEA_STATUS =
    "AA 23 AC 8F 00 00 00 00 00 03 C0 01 48 50 00 00 00 3C 00 00 00 65 28 00 00 03 00 00 00 00 00 00 00 00 68 12";
static const char *HAIER_PROBE = "FF FF 0A 00 00 00 00 00 00 01 4D 01 59";
static const char *TCL_QUERY = "BB 00 01 04 02 01 00 BD";
static const char *TCL_STATUS =
    "BB 01 00 03 37 04 00 14 88 00 00 00 00 00 00 00 00 69 23 08 00 00 00 00 00 00 00 00 00 20 66 FF 42 00 50 1D "
    "1D 1B 00 00 80 00 00 00 00 E7 00 00 00 54 40 05 05 00 00 7A 00 00 00 00 ED";

// Forget everything: no bridge, no web login, no saved protocol, no sweep, nothing sent.
static void reset() {
  bridgeStop();
  cfg.web_user[0] = cfg.web_pass[0] = 0;
  detectStop();
  protoActivate(PROTO_NONE);
  cfg.protocol = PROTO_NONE;
  cfg.proto_detected = 0;
  saves = 0;
  fromAc.clear();
  sent.clear();
  opened.clear();
}

static void testAuxListenAndSilence() {
  reset();
  detectStart(false);
  expect(detectRunning() && detectResult() == PROTO_NONE && opened == "4800E ", "listening at 4800 8E1");
  feed(PING);
  advance(20);
  expect(!detectRunning() && detectResult() == PROTO_AUX, "detect_aux_listen_only");
  expect(cfg.protocol == PROTO_AUX && cfg.proto_detected == 1 && saves == 1, "saved");
  expect(protoActive() && protoActive()->id() == PROTO_AUX && sent.empty(), "zero bytes transmitted");

  // silence_redetect_listen_only
  // The saved AUX module runs on and, as the Della's factory module, asks 20 01 without being pinged
  // only those frames, and they are no probes.
  auto onlyQueries = []() {
    const std::vector<uint8_t> q = hx("BB 00 06 80 00 00 02 00 20 01 1C 7E");
    bool only = sent.size() % q.size() == 0;
    for (size_t at = 0; only && at < sent.size(); at += q.size()) only = std::equal(q.begin(), q.end(), sent.begin() + at);
    sent.clear();
    return only;
  };
  advance(599000);
  expect(!detectRunning() && onlyQueries(), "not before 10 min");
  advance(1100);
  sent.clear();
  advance(100);
  expect(detectRunning() && sent.empty(), "silence_redetect_listen_only");
  advance(41000);  // the whole sweep
  expect(onlyQueries() && detectProbeBytes() == 0, "no probe without the user");
  expect(!detectRunning() && protoActive() && protoActive()->id() == PROTO_AUX, "the saved protocol runs on");
  expect(cfg.protocol == PROTO_AUX && saves == 1, "nothing rewritten");
  expect(!strcmp(detectStatus().c_str(), "nothing detected; using the saved AUX"), "status after the failed sweep");
  feed(PING);
  advance(20);
  expect(!strcmp(detectStatus().c_str(), "using AUX"), "status once the unit answers again");

  // A unit that is heard again keeps the silence time from starting a sweep.
  for (int i = 0; i < 140; i++) {
    feed(PING);
    advance(5000);
  }
  expect(!detectRunning(), "pings keep the link");
}

static void testListenOrder() {
  reset();
  detectStart(false);
  advance(39900);
  expect(opened == "4800E 9600N 9600N 9600E " && sent.empty(), "one module after the other, nothing sent");
  advance(18200);  // the probes
  expect(opened == "4800E 9600N 9600N 9600E 9600N 9600N 9600E 4800E ", "then the probes, then waiting on the first");
  expect(detectRunning(), "nothing heard");
  sent.clear();
  advance(59800);
  expect(detectRunning() && sent.empty(), "still waiting");
  opened.clear();
  advance(300);
  expect(opened == "4800E ", "next sweep after 60 s");
  advance(20000);  // AUX and Midea windows over, Haier's running
  advance(10000);  // TCL's
  feed(TCL_STATUS);
  advance(20);
  expect(!detectRunning() && detectResult() == PROTO_TCL && cfg.protocol == PROTO_TCL && saves == 1, "TCL heard");

  // A ping between two sweeps is taken as well.
  reset();
  detectStart(false);
  advance(65000);
  feed(PING);
  advance(20);
  expect(!detectRunning() && detectResult() == PROTO_AUX, "heard while waiting");

  // A Midea reply heard while listening.
  reset();
  detectStart(false);
  advance(12000);
  feed(MIDEA_STATUS);
  advance(20);
  expect(detectRunning() && saves == 0, "one Midea frame is not enough");
  feed(MIDEA_STATUS);
  advance(20);
  expect(!detectRunning() && detectResult() == PROTO_MIDEA && cfg.protocol == PROTO_MIDEA && saves == 1,
         "two Midea frames: saved");
}

// MIDEA_STATUS with appliance type A1 instead of AC; sync byte and checksum recomputed, so the frame itself is valid.
static const char *MIDEA_OTHER_APPLIANCE =
    "AA 23 A1 82 00 00 00 00 00 03 C0 01 48 50 00 00 00 3C 00 00 00 65 28 00 00 03 00 00 00 00 00 00 00 00 68 2A";

static void testWeakFrames() {
  // Haier: the same count of two; its window starts 20 s into the sweep.
  reset();
  detectStart(false);
  advance(22000);
  feed(HAIER_PROBE);
  advance(20);
  expect(detectRunning() && saves == 0, "one Haier frame is not enough");
  feed(HAIER_PROBE);
  advance(20);
  expect(!detectRunning() && detectResult() == PROTO_HAIER && cfg.protocol == PROTO_HAIER && saves == 1,
         "two Haier frames: saved");

  // Valid Midea frames of another appliance type never match.
  reset();
  detectStart(false);
  advance(12000);
  feed(MIDEA_OTHER_APPLIANCE);
  feed(MIDEA_OTHER_APPLIANCE);
  feed(MIDEA_OTHER_APPLIANCE);
  advance(20);
  expect(protoActive() && protoActive()->id() == PROTO_MIDEA && protoActive()->frameSeen(), "the frames are valid");
  expect(detectRunning() && saves == 0, "another appliance type: not saved");

  // One frame in each of two sweeps does not add up.
  reset();
  detectStart(false);
  advance(12000);
  feed(MIDEA_STATUS);
  advance(118000);  // the next sweep's Midea window
  expect(protoActive() && protoActive()->id() == PROTO_MIDEA, "in the second Midea window");
  feed(MIDEA_STATUS);
  advance(20);
  expect(detectRunning() && saves == 0, "frames of two windows: not saved");

  // Replies to probes: the first is not enough, the reply to the second probe completes the match.
  reset();
  detectStart(true);
  advance(40000);
  feed(MIDEA_STATUS);
  advance(20);
  expect(detectRunning() && saves == 0, "one reply to a probe is not enough");
  advance(2000);
  feed(MIDEA_STATUS);
  advance(20);
  expect(!detectRunning() && detectResult() == PROTO_MIDEA && saves == 1, "two replies: saved");
}

// A new bridge client connects and is accepted. The peers live as long as the program: the bridge keeps its pointer.
static TcpPeer &connectBridge(bool pauseEngine) {
  static TcpPeer peers[128];
  static size_t used = 0;
  TcpPeer &peer = peers[used++];
  cfg.bridge_enabled = 1;
  cfg.bridge_port = 2323;
  cfg.bridge_pause_engine = pauseEngine;
  bridgeBegin();
  WiFiServer::incoming = &peer;
  bridgeLoop();
  return peer;
}

static bool statusIs(const char *want) { return !strcmp(detectStatus().c_str(), want); }

static const char *LISTEN_ONLY = "listening only — TCP bridge connected, no probes sent";
static const char *HELD_WAITING =
    "nothing heard while a TCP bridge client was connected (no probes sent); listening, next sweep within 60 s";

// A client that connects while the sweep listens: the sweep goes on without probes. The probes follow once the client
// is gone.
static void testBridgeDuringSweep() {
  reset();
  detectStart(true);
  advance(12000);
  TcpPeer &peer = connectBridge(true);
  expect(peer.timeout == 50, "writes to the client wait 50 ms at most");
  opened.clear();
  const uint32_t probed = detectProbeBytes();
  peer.toDongle = {0x11, 0x22, 0x33};
  advance(20);
  expect(sent.empty() && peer.toDongle.empty(), "client bytes read and dropped");
  expect(statusIs(LISTEN_ONLY), "status: listening only");
  advance(28100);  // the Midea, Haier and TCL windows end
  expect(opened == "9600N 9600E 4800E ", "the listen sweep goes on under the client");
  expect(sent.empty() && detectProbeBytes() == probed, "no probe under the client");
  expect(detectRunning() && saves == 0 && statusIs(HELD_WAITING), "nothing heard, said with the reason");
  opened.clear();
  advance(60000);  // the next sweep
  expect(opened == "4800E " && sent.empty() && statusIs(LISTEN_ONLY), "repeated sweep listens only");

  peer.open = false;
  opened.clear();
  advance(100);
  expect(detectRunning() && opened == "4800E " && sent.empty(), "new sweep after the client left");
  expect(statusIs("listening for AUX"), "status once the client is gone");
  advance(40000);
  expect(sent == hx(MIDEA_QUERY), "with the probes the client held back");
}

// A unit that transmits by itself is matched while the client stays connected, and the client's bytes pass afterwards.
static void testBridgeHeldSweepFinds() {
  reset();
  detectStart(true);
  advance(5000);
  TcpPeer &peer = connectBridge(true);
  advance(10000);  // the Midea window
  feed(MIDEA_STATUS);
  advance(20);
  feed(MIDEA_STATUS);
  advance(20);
  expect(!detectRunning() && detectResult() == PROTO_MIDEA && cfg.protocol == PROTO_MIDEA && saves == 1,
         "found under the client");
  expect(statusIs("detected Midea") && bridgeEnginePaused() && sent.empty(), "paused, nothing sent");
  std::vector<uint8_t> want = hx(MIDEA_STATUS);
  const std::vector<uint8_t> one = want;
  want.insert(want.end(), one.begin(), one.end());
  expect(peer.fromDongle == want, "the unit's bytes reach the client");
  peer.toDongle = {0x55, 0x66};
  advance(20);
  expect(sent == std::vector<uint8_t>({0x55, 0x66}), "client bytes pass after the match");
  peer.open = false;
  advance(100);
  expect(!detectRunning(), "no sweep left over");
}

// A client that connects while probes go out stops them; without a saved protocol they are sent after it left.
static void testBridgeStopsProbes() {
  reset();
  detectStart(true);
  advance(42000);  // probing
  TcpPeer &peer = connectBridge(true);
  sent.clear();
  advance(20);
  expect(detectRunning() && statusIs("nothing heard; a TCP bridge client stopped the probes; listening, next sweep "
                                     "within 60 s"),
         "probes stopped");
  advance(70000);
  expect(sent.empty() && statusIs(LISTEN_ONLY), "listening goes on without probes");
  peer.open = false;
  advance(100);
  advance(40000);
  expect(sent == hx(MIDEA_QUERY), "probes after the client left");
}

// A client that comes after a finished sweep: the status says that the dongle only listens, and no probes are owed.
// The next sweep comes at its usual time, not when the client leaves.
static void testBridgeAfterSweep() {
  reset();
  detectStart(false);
  advance(59000);
  TcpPeer &peer = connectBridge(true);
  expect(statusIs(LISTEN_ONLY), "waiting under a client");
  sent.clear();
  opened.clear();
  peer.open = false;
  advance(100);
  expect(statusIs("nothing detected; listening, next sweep within 60 s"), "the earlier sweep was not held");
  expect(opened.empty() && sent.empty(), "no sweep because the client left");
  advance(60000);
  expect(!opened.empty(), "the next sweep comes at its usual time");
}

// With a saved protocol the listen sweep still runs to its end; then that protocol runs, paused under the client.
static void testBridgeSweepToSaved() {
  reset();
  cfg.protocol = PROTO_MIDEA;
  cfg.proto_detected = 1;
  detectStart(true);
  advance(5000);
  TcpPeer &peer = connectBridge(true);
  advance(36000);
  expect(!detectRunning() && protoActive() && protoActive()->id() == PROTO_MIDEA, "saved protocol runs");
  expect(sent.empty(), "paused: nothing sent");
  expect(statusIs("nothing heard while a TCP bridge client was connected (no probes sent); using the saved Midea"),
         "status of the held sweep");
  peer.open = false;
  advance(100);
  expect(!detectRunning(), "no new sweep with a saved protocol");

  // The client comes while probes go out: the saved protocol runs at once.
  reset();
  cfg.protocol = PROTO_MIDEA;
  cfg.proto_detected = 1;
  detectStart(true);
  advance(42000);  // probing
  connectBridge(true);
  sent.clear();
  advance(60000);
  expect(!detectRunning() && protoActive() && protoActive()->id() == PROTO_MIDEA, "saved protocol after probes");
  expect(sent.empty(), "paused: no probe, no poll");
  expect(statusIs("nothing heard; a TCP bridge client stopped the probes; using the saved Midea"),
         "status of the stopped probes");
}

// With any protocol running, a client owns the line: the module sends nothing and the client sees the unit's bytes.
static void testBridgePause(ProtoId id, const char *frame) {
  reset();
  TcpPeer &peer = connectBridge(true);
  protoActivate(id);
  bridgeLoop();
  sent.clear();
  advance(30000);
  feed(frame);
  advance(100);
  expect(sent.empty() && bridgeEnginePaused(), "paused module sends nothing");
  expect(peer.fromDongle == hx(frame), "unit bytes forwarded to the client");
  ClimateCommand c;
  c.mode = CL_COOL;
  String err;
  expect(!protoActive()->apply(c, err) && !strcmp(err.c_str(), "TCP bridge connected"), "commands refused");
  peer.toDongle = {0x55, 0x66};
  advance(20);
  expect(sent == std::vector<uint8_t>({0x55, 0x66}), "client bytes written, and only they");

  peer.open = false;
  advance(20);
  sent.clear();
  for (int i = 0; i < 3; i++) {
    feed(frame);
    advance(5000);
  }
  expect(!bridgeEnginePaused() && !sent.empty(), "the module sends again after the client left");
}

// With a web login the client is nobody until it has sent its AUTH line: nothing passes and nothing is paused.
static TcpPeer &loginClient() {
  fake_ms += 2000;  // past the pause behind a failed login
  reset();
  strcpy(cfg.web_user, "me");
  strcpy(cfg.web_pass, "pa:ss word");
  TcpPeer &peer = connectBridge(true);
  protoActivate(PROTO_AUX);
  sent.clear();
  return peer;
}
static std::vector<uint8_t> bytes(const std::string &s) { return std::vector<uint8_t>(s.begin(), s.end()); }

static void testBridgeLogin() {
  TcpPeer &quiet = loginClient();
  quiet.toDongle = {};
  feed(PING);
  advance(100);
  bridgeForward(0x42);
  bridgeLoop();
  expect(!bridgeEnginePaused() && !sent.empty() && quiet.fromDongle.empty(), "before AUTH: no pause, nothing to it");

  // The line in one piece, bytes for the unit behind it in the same packet.
  TcpPeer &once = loginClient();
  once.toDongle = bytes("AUTH me:pa:ss word\n\x55\x66");
  bridgeLoop();  // the bridge alone: the module has sent nothing of its own since
  expect(once.fromDongle == bytes("OK\r\n") && bridgeEnginePaused(), "logged in");
  expect(sent == std::vector<uint8_t>({0x55, 0x66}), "what follows the line reaches the unit, and the line does not");
  once.fromDongle.clear();
  bridgeForward(0x42);
  bridgeLoop();
  expect(once.fromDongle == std::vector<uint8_t>({0x42}), "and the unit's bytes reach the client");

  // Byte by byte, with a carriage return.
  TcpPeer &slow = loginClient();
  for (uint8_t c : bytes("AUTH me:pa:ss word\r\n")) {
    slow.toDongle = {c};
    bridgeLoop();
  }
  expect(slow.open && slow.fromDongle == bytes("OK\r\n") && sent.empty(), "byte by byte");

  for (const char *line : {"AUTH you:pa:ss word\n", "AUTH me:pa:ss wrong\n", "AUTH me:pa:ss word and more\n",
                           "AUTH me:pa:ss\n", "auth me:pa:ss word\n", "AUTH me:pa:ss word\r\r\n", "\n"}) {
    TcpPeer &wrong = loginClient();
    wrong.toDongle = bytes(std::string(line) + "\x55");
    bridgeLoop();
    expect(!wrong.open && wrong.fromDongle == bytes("ERR auth\r\n") && sent.empty() && !bridgeEnginePaused(), line);
  }

  // Without a newline a right beginning, a wrong one and the whole right line are answered alike: nothing before
  // 10 s, then ERR auth.
  for (const char *part : {"AUTH me:", "AUTH me:p", "AUTH me:x", "x", "AUTH me:pa:ss word", "AUTH me:pa:ss word and more"}) {
    TcpPeer &late = loginClient();
    late.toDongle = bytes(part);
    bridgeLoop();
    fake_ms += 9999;
    bridgeLoop();
    expect(late.open && late.fromDongle.empty(), (std::string("9999 ms: still waited for: ") + part).c_str());
    fake_ms += 1;
    bridgeLoop();
    expect(!late.open && late.fromDongle == bytes("ERR auth\r\n") && sent.empty(),
           (std::string("10 s without the whole line: ") + part).c_str());
  }

  // A wrong first byte does not end the line: the answer comes with the newline.
  TcpPeer &slowly = loginClient();
  slowly.toDongle = bytes("x");
  bridgeLoop();
  expect(slowly.open && slowly.fromDongle.empty(), "a wrong byte: no answer yet");
  slowly.toDongle = bytes("UTH me:pa:ss word\n");
  bridgeLoop();
  expect(!slowly.open && slowly.fromDongle == bytes("ERR auth\r\n"), "and the line is refused at its end");

  // A client that keeps sending does not hold up loop(): one pass takes 64 bytes.
  TcpPeer &flood = loginClient();
  flood.toDongle = std::vector<uint8_t>(1000, 'x');
  bridgeLoop();
  expect(flood.open && flood.toDongle.size() == 936, "64 bytes a pass");

  // After a failed login every client is turned away for 2 s.
  TcpPeer &failed = loginClient();
  failed.toDongle = bytes("AUTH me:x\n");
  bridgeLoop();
  static TcpPeer next;
  next = TcpPeer();
  WiFiServer::incoming = &next;
  fake_ms += 1999;
  bridgeLoop();
  expect(!next.open && next.fromDongle == bytes("ERR busy\r\n"), "1999 ms after a failure: turned away");
  next = TcpPeer();
  next.toDongle = bytes("AUTH me:pa:ss word\n");
  WiFiServer::incoming = &next;
  fake_ms += 1;
  bridgeLoop();
  expect(next.open && next.fromDongle == bytes("OK\r\n"), "2 s after it: taken");

  // The one slot: a second client is turned away while the first has not logged in.
  TcpPeer &first = loginClient();
  static TcpPeer second;
  second = TcpPeer();
  WiFiServer::incoming = &second;
  bridgeLoop();
  expect(first.open && !second.open && second.fromDongle == bytes("ERR busy\r\n"), "a second client");

  // Without a web login no line is asked for.
  reset();
  TcpPeer &open = connectBridge(true);
  open.toDongle = bytes("AUTH me:x\n");
  sent.clear();
  bridgeLoop();
  expect(sent == bytes("AUTH me:x\n") && open.fromDongle.empty(), "no login: everything passes as it is");
  reset();
}

static void testBridge() {
  testBridgeLogin();
  testBridgeDuringSweep();
  testBridgeHeldSweepFinds();
  testBridgeStopsProbes();
  testBridgeAfterSweep();
  testBridgeSweepToSaved();
  testBridgePause(PROTO_AUX, PING);
  testBridgePause(PROTO_MIDEA, MIDEA_STATUS);
  testBridgePause(PROTO_HAIER, HAIER_PROBE);
  testBridgePause(PROTO_TCL, TCL_STATUS);

  // A silent line while the bridge pauses the module starts no sweep; after the client left the time runs again.
  reset();
  TcpPeer &peer = connectBridge(true);
  protoActivate(PROTO_TCL);
  bridgeLoop();
  advance(660000);
  expect(!detectRunning() && sent.empty(), "no sweep under a paused module");
  peer.open = false;
  advance(601000);
  expect(detectRunning(), "sweep 10 min after the client left");

  // Pause switched off: the module keeps talking.
  reset();
  connectBridge(false);
  protoActivate(PROTO_TCL);
  advance(6000);
  expect(!bridgeEnginePaused() && !sent.empty(), "no pause when the setting is off");

  // Stopping the bridge releases a module that is no longer the running one.
  reset();
  connectBridge(true);
  protoActivate(PROTO_TCL);
  bridgeLoop();
  protoActivate(PROTO_MIDEA);
  bridgeStop();
  protoActivate(PROTO_TCL);
  sent.clear();
  advance(100);
  expect(!sent.empty(), "released by bridgeStop");
}

// Before an update (bridgeDropForUpdate): what the client has sent goes to the unit, the client is told and gone.
static std::string told(const TcpPeer &p) { return std::string(p.fromDongle.begin(), p.fromDongle.end()); }
static void testBridgeDrop() {
  reset();
  TcpPeer &peer = connectBridge(true);
  protoActivate(PROTO_AUX);
  bridgeLoop();
  sent.clear();
  peer.toDongle.assign(150, 0x5A);
  uint32_t start = fake_ms;
  bridgeDropForUpdate();
  expect(sent == std::vector<uint8_t>(150, 0x5A), "all the client's waiting bytes reach the unit, in order");
  expect(told(peer) == "ERR update\r\n" && !peer.open && !peer.aborted, "told, then closed");
  expect(!bridgeClientConnected() && !bridgeEnginePaused(), "no client, module not paused");
  expect(fake_ms - start >= 600, "quiet before the close and after it");

  // Bytes that arrive during the quiet time are written too; a client that never stops is cut off at the drain time.
  reset();
  TcpPeer &late = connectBridge(true);
  bridgeLoop();
  sent.clear();
  static TcpPeer *feeding;
  feeding = &late;
  late.toDongle = {0x01};
  onDelay = [](uint32_t since) {
    if (since == 200) feeding->toDongle = {0x02};
  };
  bridgeDropForUpdate();
  onDelay = nullptr;
  expect(sent == std::vector<uint8_t>({0x01, 0x02}), "a byte 200 ms later is still written");
  reset();
  TcpPeer &endless = connectBridge(true);
  bridgeLoop();
  sent.clear();
  feeding = &endless;
  onDelay = [](uint32_t since) {
    if (since % 100 == 0 && feeding->open) feeding->toDongle.push_back(0x33);
  };
  start = fake_ms;
  bridgeDropForUpdate();
  onDelay = nullptr;
  expect(!endless.open && fake_ms - start <= 1000 + 300 + 1 && sent.size() >= 9, "a client that never stops: 1 s");

  // Not logged in: nothing reaches the unit, but the line is sent.
  TcpPeer &stranger = loginClient();
  stranger.toDongle = bytes("AUTH me:pa");
  bridgeLoop();
  stranger.toDongle = {0x44};
  bridgeDropForUpdate();
  expect(sent.empty() && told(stranger) == "ERR update\r\n" && !stranger.open, "not logged in: nothing to the unit");

  // Detection running or no TX pin: counted, not written.
  reset();
  canSend = false;
  TcpPeer &rxOnly = connectBridge(true);
  bridgeLoop();
  uint32_t lost = bridgeBytesDropped();
  rxOnly.toDongle = {0x01, 0x02, 0x03};
  bridgeDropForUpdate();
  expect(sent.empty() && bridgeBytesDropped() - lost == 3, "no TX: counted as dropped");
  canSend = true;

  // A connection that waits to be accepted is told and closed; the server takes clients afterwards.
  reset();
  connectBridge(true);
  static TcpPeer waiting;
  waiting = TcpPeer();
  waiting.stuck = true;
  WiFiServer::incoming = &waiting;
  bridgeDropForUpdate();
  expect(told(waiting) == "ERR update\r\n" && !waiting.open && waiting.aborted && !WiFiServer::incoming,
         "a waiting connection is turned away");
  // Also one that answers is reset, not closed: nothing of it waits for the peer.
  reset();
  connectBridge(true);
  static TcpPeer answering;
  answering = TcpPeer();
  WiFiServer::incoming = &answering;
  bridgeDropForUpdate();
  expect(told(answering) == "ERR update\r\n" && answering.aborted, "a waiting connection is reset");
  static TcpPeer again;
  again = TcpPeer();
  WiFiServer::incoming = &again;
  bridgeLoop();
  expect(bridgeClientConnected() && again.open, "a client is taken on the next pass");

  // A login pause that runs still runs afterwards.
  TcpPeer &wrong = loginClient();
  wrong.toDongle = bytes("AUTH x:y\n");
  bridgeLoop();
  bridgeDropForUpdate();
  static TcpPeer next;
  next = TcpPeer();
  WiFiServer::incoming = &next;
  bridgeLoop();
  expect(told(next) == "ERR busy\r\n", "the pause behind a failed login is kept");

  // Stopping without a bridge does nothing.
  reset();
  bridgeDropForUpdate();
  expect(!bridgeClientConnected(), "no server");
  fake_ms += 2000;  // past the pause behind the failed login, for the tests that follow
}

// A command queued while AUX was not running is gone when AUX starts.
static void testNoStaleAuxCommand() {
  reset();
  AcCommand c;
  c.power = 1;
  String err;
  expect(!auxQueueCommand(c, err), "no queue without the AUX module: not taken");
  protoActivate(PROTO_AUX);
  feed(PING);
  advance(100);
  expect(sent.size() == 12 && sent[2] == 0x01, "only the ping reply: no command sequence");
}

static void testProbes() {
  reset();
  detectStart(true);
  advance(40000);
  std::vector<uint8_t> want = hx(MIDEA_QUERY);
  expect(sent == want, "first probe after the listen windows");
  advance(18100);  // 3 probes x 2 s x 3 protocols
  want.clear();
  for (const char *frame : {MIDEA_QUERY, HAIER_PROBE, TCL_QUERY}) {
    for (int i = 0; i < 3; i++) {
      auto v = hx(frame);
      want.insert(want.end(), v.begin(), v.end());
    }
  }
  expect(sent == want, "3 tries each: Midea, Haier, TCL, and nothing else");
  expect(detectRunning() && detectResult() == PROTO_NONE && saves == 0, "nothing found");
  sent.clear();
  advance(118000);  // the wait and the whole next sweep
  expect(sent == want, "the repeated sweep probes too while no protocol is saved");

  // A unit that answers the TCL probe.
  reset();
  detectStart(true);
  advance(52500);
  sent.clear();
  feed(TCL_STATUS);
  advance(20);
  expect(detectResult() == PROTO_TCL && cfg.protocol == PROTO_TCL && cfg.proto_detected == 1 && saves == 1,
         "TCL found by probe");
  expect(sent == hx(TCL_QUERY), "the winner runs and polls");

  // No match with a saved protocol: it runs again and polls, and a unit that speaks only when asked is found.
  reset();
  cfg.protocol = PROTO_MIDEA;
  cfg.proto_detected = 1;
  detectStart(true);
  advance(58100);
  expect(!detectRunning() && protoActive() && protoActive()->id() == PROTO_MIDEA, "saved protocol runs again");
  sent.clear();
  advance(2000);
  expect(!sent.empty(), "and talks to the unit");
}

// The sweeps the dongle starts by itself (detectStart(false)): with no protocol saved they probe, a saved protocol is
// only listened for, and the bridge pause and a receive-only wiring hold as for the Detect button.
static void testAutomaticProbes() {
  std::vector<uint8_t> all;
  for (const char *frame : {MIDEA_QUERY, HAIER_PROBE, TCL_QUERY}) {
    for (int i = 0; i < 3; i++) {
      auto v = hx(frame);
      all.insert(all.end(), v.begin(), v.end());
    }
  }
  reset();
  detectStart(false);
  advance(39900);
  expect(sent.empty(), "automatic: nothing sent while listening");
  advance(18200);
  expect(sent == all && saves == 0, "automatic: the same read-only queries as Detect protocol");

  // A Midea unit that speaks only when asked.
  reset();
  detectStart(false);
  advance(40000);
  feed(MIDEA_STATUS);
  advance(2020);
  feed(MIDEA_STATUS);
  advance(20);
  expect(!detectRunning() && detectResult() == PROTO_MIDEA && cfg.protocol == PROTO_MIDEA && cfg.proto_detected == 1 &&
             saves == 1,
         "automatic: found by probe and saved");

  // The relisten of a saved protocol.
  reset();
  cfg.protocol = PROTO_MIDEA;
  cfg.proto_detected = 1;
  uint32_t before = detectProbeBytes();
  detectStart(false);
  advance(40100);
  expect(!detectRunning() && detectProbeBytes() == before, "saved protocol: no probe");

  // A TCP bridge client owns the line from the start; the queries follow once it is gone.
  reset();
  TcpPeer &peer = connectBridge(true);
  before = detectProbeBytes();
  detectStart(false);
  advance(130000);  // two sweeps
  expect(sent.empty() && detectProbeBytes() == before && statusIs(LISTEN_ONLY), "automatic: none under a client");
  peer.open = false;
  advance(58200);
  expect(sent == all, "automatic: the held queries after the client left");

  // A receive-only wiring.
  reset();
  canSend = false;
  before = detectProbeBytes();
  detectStart(false);
  advance(200000);
  expect(sent.empty() && detectProbeBytes() == before && detectRunning(), "automatic: receive only never sends");
  canSend = true;
}

// A frame's bytes as a 4800 baud receiver sees them when they are sent at 9600 baud 8N1: every bit sent lasts half a
// received bit.
static std::vector<uint8_t> resample(const std::vector<uint8_t> &msg, size_t want) {
  std::vector<int> line;
  while (line.size() < want * 48) {
    for (uint8_t b : msg) {
      line.push_back(0);
      for (int k = 0; k < 8; k++) line.push_back((b >> k) & 1);
      line.push_back(1);
    }
    line.insert(line.end(), 20, 1);
  }
  std::vector<uint8_t> out;
  size_t i = 0;
  while (out.size() < want && i + 22 < line.size()) {
    if (line[i]) { i++; continue; }  // wait for a start bit
    uint8_t b = 0;
    for (int k = 0; k < 8; k++) b |= line[i + 1 + 2 * (k + 1)] << k;
    out.push_back(b);
    i += 22;  // start, 8 data, parity, stop, two line bits each
  }
  return out;
}

static void testNoise() {
  reset();
  detectStart(false);
  auto query = hx(MIDEA_QUERY);
  std::vector<uint8_t> raw;
  while (raw.size() < 2000) raw.insert(raw.end(), query.begin(), query.end());
  raw.resize(2000);
  const uint32_t before = auxStats().rx_frames;
  feed(raw);
  advance(20);
  auto garbage = resample(query, 2000);
  expect(garbage.size() == 2000, "2000 bytes of resampled line");
  feed(garbage);
  advance(500);
  expect(auxStats().rx_frames == before && detectRunning() && saves == 0, "noise_not_aux");

  // Noise that holds AUX headers (BB 00). First a length byte of 26, one above the limit, on a frame whose CRC is
  // right: only the length rule rejects it.
  std::vector<uint8_t> tooLong = {0xBB, 0x00, 0x07, 0x00, 0x00, 0x00, 26, 0x00};
  tooLong.resize(8 + 26, 0x00);
  const uint16_t crc = auxCrc(tooLong.data(), tooLong.size());
  tooLong.push_back(crc >> 8);
  tooLong.push_back(crc & 0xFF);
  feed(tooLong);
  advance(500);
  expect(auxStats().rx_frames == before && detectRunning() && saves == 0, "length above 25 is not AUX");

  // Then a frame of full length with a wrong CRC (the captured ping ends 43 FF): only the CRC rejects it.
  const uint32_t crcErrors = auxStats().rx_crc_errors;
  feed("BB 00 01 00 00 00 00 00 43 FE");
  advance(500);
  expect(auxStats().rx_crc_errors == crcErrors + 1, "the frame was complete");
  expect(auxStats().rx_frames == before && detectRunning() && saves == 0, "wrong CRC is not AUX");

  // A TCL reply is no AUX frame.
  feed(TCL_STATUS);
  advance(20);
  expect(auxStats().rx_frames == before && detectRunning(), "tcl_reply_not_aux");
}

// A module started while a client owns the line sends nothing, before the bridge has had a pass.
static void testPauseInherited() {
  for (ProtoId id : {PROTO_AUX, PROTO_MIDEA, PROTO_HAIER, PROTO_TCL}) {
    reset();
    connectBridge(true);
    protoActivate(id);
    sent.clear();
    for (int i = 0; i < 5; i++) {
      protoActive()->loop();
      fake_ms += 10;
    }
    expect(sent.empty(), "activated under a pause: silent");
  }
}

// A client that connects during a sweep with probes gets no probe on its line.
static void testNoProbeUnderPause() {
  reset();
  detectStart(true);
  advance(30000);
  connectBridge(true);
  sent.clear();
  const uint32_t before = detectProbeBytes();
  advance(40000);
  expect(sent.empty() && detectProbeBytes() == before, "no probe while the client owns the line");
}

// TX looped back to RX: the probes come back and are not a unit.
static void testEchoIsNoMatch() {
  reset();
  detectStart(true);
  advance(40000);  // the first Midea probe has just gone out
  feed(MIDEA_QUERY);
  advance(20);
  feed(MIDEA_QUERY);
  advance(20);
  expect(protoActive() && protoActive()->id() == PROTO_MIDEA, "in the Midea probe window");
  expect(detectRunning() && saves == 0, "Midea echo: no match");
  advance(5960);  // the first Haier probe has just gone out
  feed(HAIER_PROBE);
  advance(20);
  feed(HAIER_PROBE);
  advance(20);
  expect(protoActive() && protoActive()->id() == PROTO_HAIER, "in the Haier probe window");
  expect(detectRunning() && saves == 0, "Haier echo: no match");
}

static void testBridgeLimits() {
  // One chunk of the client's bytes per pass.
  reset();
  TcpPeer &peer = connectBridge(true);
  peer.toDongle.assign(200, 0x5A);
  sent.clear();
  bridgeLoop();
  expect(sent.size() == 64 && peer.toDongle.size() == 136, "64 bytes in one pass");
  bridgeLoop();
  expect(sent.size() == 128, "the next 64 in the next");

  // A client that takes nothing: 256 bytes wait, the rest is counted.
  reset();
  TcpPeer &slow = connectBridge(true);
  slow.room = 0;
  const uint32_t lost = bridgeBytesDropped();
  for (int i = 0; i < 300; i++) bridgeForward(static_cast<uint8_t>(i));
  expect(bridgeBytesDropped() - lost == 44 && slow.fromDongle.empty(), "overflow counted");
  slow.room = 1000;
  bridgeLoop();
  expect(slow.fromDongle.size() == 256 && slow.fromDongle[0] == 0 && slow.fromDongle[255] == 255, "kept bytes follow");

  // A full buffer is not written from bridgeForward(), even when the client would take it: one write per bridgeLoop().
  reset();
  TcpPeer &late = connectBridge(true);
  const uint32_t full = bridgeBytesDropped();
  for (int i = 0; i < 300; i++) bridgeForward(static_cast<uint8_t>(i));
  expect(late.fromDongle.empty() && bridgeBytesDropped() - full == 44, "no write outside bridgeLoop");
  bridgeLoop();
  expect(late.fromDongle.size() == 256, "written by the pass");

  // Receive-only wiring: client bytes are counted as dropped, and a sweep sends no probe.
  reset();
  canSend = false;
  TcpPeer &rxOnly = connectBridge(true);
  const uint32_t before = bridgeBytesDropped();
  rxOnly.toDongle = {0x01, 0x02};
  bridgeLoop();
  expect(sent.empty() && bridgeBytesDropped() - before == 2, "no TX: client bytes counted");
  reset();
  detectStart(true);
  advance(41000);
  expect(sent.empty() && detectResult() == PROTO_NONE, "no TX: listen only sweep");
  canSend = true;
}

// The host name follows the detected protocol (autoname.h): renamed and saved once; the MQTT base topic stays.
static void testAutoName() {
  reset();
  strcpy(cfg.hostname, "minisplitbuddy-123456");
  cfg.mqtt_prefix[0] = 0;
  detectStart(false);
  advance(30000);
  expect(!strcmp(cfg.hostname, "minisplitbuddy-123456") && saves == 0, "nothing heard: nothing renamed or written");
  reset();
  detectStart(false);
  feed(PING);
  advance(20);
  expect(!strcmp(cfg.hostname, "aux-123456") && !strcmp(cfg.mqtt_prefix, "minisplitbuddy-123456") && saves == 1,
         "match: renamed and saved once");
  // Heard again with the right name: no write.
  detectStart(false);
  feed(PING);
  advance(20);
  expect(saves == 1, "already named: no write");
  // Another protocol: the name follows, the base topic keeps the first one.
  detectStart(false);
  advance(30000);
  feed(TCL_STATUS);
  advance(20);
  expect(!strcmp(cfg.hostname, "tcl-123456") && !strcmp(cfg.mqtt_prefix, "minisplitbuddy-123456") && saves == 2,
         "re-detected: renamed again");
  reset();
  strcpy(cfg.hostname, "bedroom");
  cfg.mqtt_prefix[0] = 0;
  detectStart(false);
  feed(PING);
  advance(20);
  expect(!strcmp(cfg.hostname, "bedroom") && !cfg.mqtt_prefix[0] && saves == 1, "a user's name stays");
  cfg.hostname[0] = 0;
}

// The saved protocol's module cannot be allocated when a sweep that found nothing hands the line back to it.
static bool noModuleMemory = false;
static AcProtocol *mideaOrNone() { return noModuleMemory ? nullptr : mideaModule.create(); }
static void testSavedModuleWithoutMemory() {
  reset();
  static ProtoModule module = mideaModule;
  module.create = mideaOrNone;
  protoRegister(module);
  cfg.protocol = PROTO_MIDEA;
  cfg.proto_detected = 1;
  noModuleMemory = true;
  detectStart(false);
  advance(41000);
  expect(!detectRunning() && !protoActive() && !strcmp(detectStatus().c_str(), "no memory for the protocol module"),
         "no memory: no module, and the reason");
  advance(120000);
  expect(!detectRunning() && !protoActive(), "while there is none");
  noModuleMemory = false;
  advance(60100);
  expect(!detectRunning() && protoActive() && protoActive()->id() == PROTO_MIDEA, "the saved protocol is tried again");
  protoActivate(PROTO_NONE);
  protoRegister(mideaModule);
  advance(120000);
  expect(!protoActive(), "a module that was ended on purpose stays ended");
}

int main() {
  cfg.aux_enabled = 1;
  cfg.ping_reply = 1;
  cfg.poll_ms = 7000;
  cfg.reply_timeout_ms = 580;
  cfg.packet_timeout_ms = 150;
  protoRegister(auxModule);
  protoRegister(mideaModule);
  protoRegister(haierModule);
  protoRegister(tclModule);

  // api_core.h: apiClimateJson() puts the name between quotes without escaping it, into a buffer of 48 bytes.
  for (ProtoId id : {PROTO_AUX, PROTO_MIDEA, PROTO_HAIER, PROTO_TCL}) {
    const std::string name = protoName(id);
    protoActivate(id);
    expect(protoActive() && name == protoActive()->name(), "the registered name is the module's");
    protoActivate(PROTO_NONE);
    expect(!name.empty() && name.size() <= 32 &&
               name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789") ==
                   std::string::npos,
           "a protocol name needs no JSON escaping and fits");
  }

  testAuxListenAndSilence();
  testListenOrder();
  testProbes();
  testAutomaticProbes();
  testWeakFrames();
  testNoise();
  testBridge();
  testBridgeDrop();
  testNoStaleAuxCommand();
  testPauseInherited();
  testNoProbeUnderPause();
  testEchoIsNoMatch();
  testBridgeLimits();
  testAutoName();
  testSavedModuleWithoutMemory();
  printf("detect: %d checks, %d failures\n", checks, fails);
  return fails ? 1 : 0;
}
