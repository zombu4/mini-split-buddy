// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of the two senders of the longest state document:
// stateJson() of src/web.cpp (GET /api/state and the MQTT state) and the event stream writer of src/apiv1.cpp. run.sh
// cuts both out of their files: the rest of those is the web server.
// Writes the /api/state document to the file named in the first argument, for a JSON parser to read. With a second
// argument it prints the document in 64 configurations instead, which run.sh reads with a JSON parser.
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <algorithm>
#include <time.h>
#include "acaux.h"
#include "acuart.h"
#include "api_core.h"
#include "bridge.h"
#include "cleansched.h"
#include "config.h"
#include "diag.h"
#include "hal/net.h"
#include "hal/station.h"
#include "hal/sys.h"
#include "hal/wallclock.h"
#include "mqtt.h"
#include "netmgr.h"
#include "protodetect.h"
#include "proto/registry.h"
#include "safemode.h"
#include "settings.h"
#include "tzrule.h"
#include "hal/tls.h"
#include "tls_budget.h"

uint32_t fake_ms = 100000;
EspStub ESP;
WiFiStub WiFi;
Config cfg;
BootMode gBootMode = BOOT_SAFE;

static int fails = 0, checks = 0;
static void expect(bool ok, const char *what) { checks++; if (!ok) { fails++; printf("FAIL: %s\n", what); } }

// ---- What stateJson() reads, with every value as long as it gets.
static AcState state;
static AcStats stats;
const AcState &auxState() { return state; }
const AcStats &auxStats() { return stats; }
uint32_t auxLastPingMs() { return 1; }
const char *modeName(uint8_t) { return "fan_only"; }
const char *fanName(uint8_t) { return "medium"; }
uint32_t safeModeCrashCount() { return 4294967295u; }
const char *resetReasonText() { return "Software/System restart"; }
String diagPrevJson() { return String("{}"); }
String diagPrevText() { return String("none"); }
uint32_t diagDisconnects() { return 4294967295u; }
String netStatusText() { return String("connected"); }
bool mqttConnected() { return true; }
String acUartDescribe() { return String("HW UART0 TX1 RX3 4800 8E1"); }
const char *acUartError() { return ""; }
String detectStatus() { return String("nothing heard while a TCP bridge client was connected (no probes sent)"); }
static const char *ignoredPins = "led_pin";
std::string settingsIgnoredPins(const Config &) { return ignoredPins; }
bool bridgeEnginePaused() { return false; }
static bool bridgeThere = false;
bool bridgeClientConnected() { return bridgeThere; }
// The main heap as apiMakeRoom() finds it: heapFree, plus STREAM_BACK for every stream of the case that has been reset.
static const uint32_t STREAM_BACK = 264;  // the least a reset gives back: control block and context
static uint32_t heapFree = 0, heapBlock = tlsbudget::KEPT_BLOCK;
static int looks = 0;
static std::vector<const TcpPeer *> heapPeers;
namespace hal::tls {
bool streamsFit(size_t streams, bool bridgeOpen, uint32_t &free, uint32_t &block) {
  looks++;
  free = heapFree;
  for (const TcpPeer *p : heapPeers) free += p->aborted ? STREAM_BACK : 0;
  block = heapBlock;
  return tlsbudget::streamsFit(free, block, streams, bridgeOpen);
}
}
// What apiMakeRoom() hands to the online job.
static int noted = 0;
static struct { uint32_t free, block; size_t open, kept; } note = {};
void onlineNoteRoom(uint32_t free, uint32_t block, size_t openBefore, size_t openAfter) {
  noted++;
  note = {free, block, openBefore, openAfter};
}
String bridgeClientIp() { return String("255.255.255.255"); }
uint32_t bridgeBytesToAc() { return 4294967295u; }
uint32_t bridgeBytesFromAc() { return 4294967295u; }
uint32_t bridgeBytesDropped() { return 4294967295u; }
void timeText(const struct tm &, char (&out)[24]) { strcpy(out, "2026-12-28 23:59:59"); }
static const AcProtocol *active;
const AcProtocol *apiProtocol() { return active; }
CleanScheduler &cleanScheduler() { static CleanScheduler s; return s; }
std::string CleanScheduler::json(const Config &, time_t, const AcProtocol *) const { return "{}"; }

// The longest "climate": every setting failed, replaced and numbered, and the longest extras a module builds (their
// longest buffer, Midea's, holds 512 characters).
static const std::string &longestClimate() {
  static std::string j;
  if (j.empty()) {
    ClimateState st{};
    st.valid = true;
    st.mode = CL_FAN;
    st.fan = CF_MEDIUM;
    st.swing = CS_HORIZONTAL;
    st.target = st.room = st.outdoor = -100.5f;
    st.error = 255;
    st.errorKnown = true;
    uint16_t seq[AK_COUNT];
    for (uint16_t &n : seq) n = 65535;
    const std::string extras = "{\"last_error\":\"" + std::string(511 - 17, 'x') + "\"}";
    const KeyMask all = ~static_cast<KeyMask>(0) >> (8 * sizeof(KeyMask) - AK_COUNT);
    UnitCodes codes;  // every code a protocol could hold
    codes.known = true;
    memset(codes.bits, 0xFF, sizeof(codes.bits));
    j = apiClimateJson("Haier", true, &st, extras, 65535, all, seq, all, &codes);
  }
  return j;
}
static std::string currentClimate;  // what the event streams see
String climateJson() { return String(currentClimate.c_str()); }

// A module that is only its identity.
struct Named : AcProtocol {
  ProtoId pid = PROTO_AUX;
  ClimateState neutral{};
  UnitReadings sample;
  void readings(UnitReadings &out) const override { out = sample; }
  ProtoId id() const override { return pid; }
  const char *name() const override { return "Haier"; }
  LineSettings line() const override { return LineSettings{4800, 8, 'E', 1}; }
  void begin() override {}
  void end() override {}
  void loop() override {}
  bool linkUp() const override { return false; }
  bool busy() const override { return false; }
  void numbered(uint16_t) override {}
  uint16_t unfinished() const override { return 0; }
  KeyMask failedKeys() const override { return 0; }
  const ClimateState &state() const override { return neutral; }
  uint32_t caps() const override { return 0; }
  void targetRange(ClMode, float &, float &) const override {}
  bool apply(const ClimateCommand &, String &) override { return false; }
  void extrasJson(String &) const override {}
  bool applyExtra(const String &, const String &, String &) override { return false; }
  size_t probe(uint8_t *, size_t) const override { return 0; }
  bool frameSeen() const override { return false; }
  void setListenOnly(bool) override {}
  void setPaused(bool) override {}
  uint32_t trafficCount() const override { return 0; }
};

// What handleEvents() and apiLoop() reach outside the streams: the web server's client, the job in hand, the commands.
struct FakeServer {
  hal::net::TcpClient held;
  int status = 0;
  hal::net::TcpClient &client() { return held; }
  template <class Type, class Body> void send(int code, const Type &, const Body &) { status = code; }
};
static FakeServer server;
static FakeServer *web = &server;
static bool flashing = false, installing = false, busy = false;
static bool webAuthOk() { return true; }
bool flashWriteActive() { return flashing; }
bool onlineActive() { return installing; }
bool onlineBusy() { return busy; }
namespace hal::http { constexpr bool TAKES_BUSY_REQUESTS = true; }
static void observeFailures() {}
static struct { void poll(const AcProtocol *) {} } commandSeq;
static int lastMode = -1;
static ProtoId lastModeOf = PROTO_NONE;
void apiStop();

// jsonEsc(), hex(), stateJson() and its helpers; EventClient, pumpStream(), serveStreams(); handleEvents(), apiLoop(),
// apiStop(), apiMakeRoom()
#include "msb_state.inc"

// Round 22 R22-1: events are handed to the send buffer as it has room, without a write that waits.
static std::string got(const TcpPeer &peer) { return std::string(peer.fromDongle.begin(), peer.fromDongle.end()); }
static std::string eventOf(const std::string &climate) { return "event: state\ndata: " + climate + "\n\n"; }
// passes of loop(), 10 ms apart, the send buffer giving room bytes of room in each.
static void passes(TcpPeer &peer, size_t room, int n) {
  for (int i = 0; i < n; i++) {
    peer.room = room;
    fake_ms += 10;
    serveStreams();
  }
}
static void connect(EventClient &s, TcpPeer &peer) {
  s.client.peer = &peer;
  s.used = true;
  s.text = String();
  s.off = 0;
  s.lastMs = fake_ms;
}

static void testStreams() {
  const std::string longest = eventOf(longestClimate()), small = eventOf("{}");
  expect(longestClimate().size() <= tlsbudget::CLOUD_DOC, "the longest state fits what the cloud link makes room for");
  expect(longest.size() > 2 * TCP_MSS, "sse: the longest event is longer than the send buffer");
  TcpPeer peer, other;
  peer.waits = other.waits = true;  // a write of more than the room would wait, as the core does, and send it all
  EventClient &s = streams[0];
  currentClimate = longestClimate();
  connect(s, peer);

  // Room for 30 bytes a pass: each pass hands over that much and no more, so that write() never waits.
  passes(peer, 30, 26);
  const size_t first = got(peer).size();
  expect(first > 0 && first <= 780 && longest.compare(0, first, got(peer)) == 0, "sse: the event goes out in pieces");
  // The state changes while a rest is out: the event under way is finished first, then the newest state follows.
  currentClimate = "{\"a\":1}";
  passes(peer, 30, 26);
  currentClimate = "{}";
  passes(peer, 100, 60);
  expect(got(peer) == longest + small && s.used, "sse: whole events, one after the other, the newest state");
  passes(peer, 100, 60);
  expect(got(peer) == longest + small, "sse: an unchanged state is not sent again");

  // The keep-alive, in pieces too; the event it follows is not sent again.
  peer.fromDongle.clear();
  fake_ms += SSE_KEEPALIVE_MS;
  passes(peer, 5, 60);
  expect(got(peer) == SSE_COMMENT, "sse: keep-alive");
  peer.fromDongle.clear();
  fake_ms += SSE_KEEPALIVE_MS;
  passes(peer, 100, 60);
  expect(got(peer) == SSE_COMMENT, "sse: the next keep-alive");

  // A client without room holds nothing up: the other one gets its events; after SSE_STALL_MS it is closed.
  peer.fromDongle.clear();
  EventClient &t = streams[1];
  connect(t, other);
  currentClimate = longestClimate();
  other.room = 65536;
  passes(peer, 0, 60);
  expect(got(other) == longest && peer.fromDongle.empty() && s.used && t.used, "sse: a full client waits alone");
  passes(peer, 0, 3000);
  expect(!s.used && !peer.open && t.used, "sse: a client that takes nothing for 30 s is closed");

  // A client that takes its event too slowly is closed although it takes something in every pass.
  TcpPeer drip;
  drip.waits = true;
  connect(s, drip);
  passes(drip, 0, 30);
  expect(s.used, "sse: queued");
  for (int i = 0; i < 40 && s.used; i++) {
    fake_ms += 990;
    passes(drip, 1, 1);
  }
  expect(!s.used && !drip.open && !got(drip).empty() && got(drip).size() < longest.size(),
         "sse: 30 s for the whole event");
  dropStream(t);

  // Before an update or an online check (apiStop) every stream is reset, so that no control block is left closing: one
  // that has all its text and one whose peer takes nothing. A stream that ends by itself is closed, not reset.
  expect(!peer.aborted && !drip.aborted && !other.aborted, "sse: a stalled or dropped stream is only closed");
  TcpPeer ready, gone;
  gone.stuck = true;
  gone.room = 0;
  connect(s, ready);
  connect(t, gone);
  passes(ready, 65536, 1);
  apiStop();
  expect(ready.aborted && gone.aborted && !ready.open && !gone.open && !s.used && !t.used && !s.client && !t.client,
         "sse: apiStop resets every stream and lets go of it");
}

// Addendum 31: an online check resets event streams only where the memory is short. a is in slot 0 and b in slot 1,
// each open if asked for; bFirst makes b the older one. Says which are left: "ab", "a", "b" or "".
static_assert(SSE_MAX == 2, "tools/heap_budget.py prints the figure for one and for both streams");
static std::string room(uint32_t free, bool a, bool b, bool bFirst = false, bool aGone = false) {
  static TcpPeer peers[2];
  apiStop();
  peers[0] = TcpPeer();
  peers[1] = TcpPeer();
  heapPeers.clear();
  const bool use[2] = {a, b};
  for (int i = 0; i < 2; i++) {
    if (!use[i]) continue;
    connect(streams[i], peers[i]);
    streams[i].opened = (i == 1) == bFirst ? 1 : 2;
  }
  if (aGone) peers[0].open = false;
  else if (a) heapPeers.push_back(&peers[0]);
  if (b) heapPeers.push_back(&peers[1]);
  heapFree = free;
  looks = noted = 0;
  apiMakeRoom();
  return std::string(streams[0].used ? "a" : "") + (streams[1].used ? "b" : "");
}

static void testMakeRoom() {
  expect(room(0, false, false) == "" && looks == 0, "room: no stream, no look");
  expect(room(24824, true, false) == "a", "room: one stream at its need");
  expect(room(24823, true, false) == "", "room: one stream, one byte under");
  expect(room(26968, true, true) == "ab" && looks == 1, "room: two streams at their need");
  expect(room(26967, true, true) == "b", "room: two, one byte under: the older is reset");
  expect(room(26967, true, true, true) == "a", "room: the older one in the other slot");
  expect(room(24824 - STREAM_BACK, true, true) == "b", "room: the reset's memory counts at the next look");
  expect(room(24824 - STREAM_BACK - 1, true, true) == "" && looks == 2, "room: both reset");
  bridgeThere = true;
  expect(room(26704, true, true) == "ab", "room: a bridge client's memory is not asked for twice");
  expect(room(26703, true, true) == "b", "room: with a bridge client, one byte under for two");
  expect(room(24560, true, false) == "a" && room(24559, true, false) == "", "room: with a bridge client, one stream");
  bridgeThere = false;
  // The first look's readings, the streams open before it and those kept.
  expect(room(26967, true, true) == "b" && noted == 1 && note.free == 26967 && note.block == tlsbudget::KEPT_BLOCK &&
             note.open == 2 && note.kept == 1,
         "room: the first look is noted, two open, one kept");
  expect(room(100000, false, false) == "" && noted == 0, "room: no stream, nothing noted");
  heapBlock = tlsbudget::KEPT_BLOCK - 1;
  expect(room(100000, true, true) == "", "room: no block");
  heapBlock = tlsbudget::KEPT_BLOCK;
  expect(room(24824, true, true, false, true) == "b" && looks == 1, "room: a gone client is dropped and not counted");

  // A kept stream is held: however long the check takes, it is not closed as stalled, and then gets the newest state.
  TcpPeer peer;
  apiStop();
  heapPeers.clear();
  currentClimate = "{}";
  connect(streams[0], peer);
  passes(peer, 65536, 60);
  peer.fromDongle.clear();
  heapFree = 100000;
  apiMakeRoom();
  for (int i = 0; i < 4; i++) {
    fake_ms += SSE_STALL_MS - 1;
    apiHoldStreams();
  }
  currentClimate = "{\"a\":1}";
  expect(got(peer).empty(), "hold: nothing is written");
  fake_ms += SSE_STALL_MS + 1000;  // a last step that blocks, with no further hold behind it
  passes(peer, 65536, 60);
  expect(streams[0].used && got(peer) == eventOf("{\"a\":1}"), "hold: kept, then the newest state");
  // A check that ends before apiLoop() has seen it.
  peer.fromDongle.clear();
  apiMakeRoom();
  fake_ms += SSE_STALL_MS + 1000;
  passes(peer, 65536, 1);
  expect(streams[0].used, "hold: from the look on");
  apiStop();
}

// A pass of loop() while a job runs: a check keeps the streams and writes nothing, an install and an upload reset them.
static void testLoop() {
  active = nullptr;
  struct Job { bool flashing, installing, busy, kept, written; const char *what; };
  for (const Job &j : {Job{false, false, false, true, true, "loop: without a job the stream is served"},
                       Job{false, false, true, true, false, "loop: a check keeps the stream and writes nothing"},
                       Job{false, true, true, false, false, "loop: an install resets the stream"},
                       Job{true, false, false, false, false, "loop: an upload resets the stream"}}) {
    TcpPeer peer;
    peer.room = 65536;
    apiStop();
    currentClimate = "{}";
    connect(streams[0], peer);
    flashing = j.flashing;
    installing = j.installing;
    busy = j.busy;
    fake_ms += SSE_POLL_MS;
    apiLoop();
    expect(streams[0].used == j.kept && peer.open == j.kept && peer.aborted == !j.kept &&
               got(peer) == (j.written ? eventOf("{}") : std::string()),
           j.what);
    flashing = installing = busy = false;
    apiStop();
  }
  // Held over a check of more than SSE_STALL_MS, then served.
  TcpPeer peer;
  peer.room = 65536;
  connect(streams[0], peer);
  busy = true;
  for (int i = 0; i < 4; i++) {
    fake_ms += SSE_STALL_MS - 1;
    apiLoop();
  }
  busy = false;
  fake_ms += SSE_POLL_MS;
  apiLoop();
  expect(streams[0].used && got(peer) == eventOf("{}"), "loop: kept through a long check, then the state");
  apiStop();
}

// A new stream: the web server's handle is emptied, so that what the busy pass does with the server's client
// (hal/esp8266/http_inl.h, serveBusy: flush, then stop) leaves the stream alone.
static void testEvents() {
  apiStop();
  TcpPeer peer;
  peer.room = 65536;
  server.held.peer = &peer;
  handleEvents();
  expect(!server.held && streams[0].used && streams[0].client.peer == &peer, "events: the server lets go");
  if (server.held.flush(500)) server.held.stop();
  expect(peer.open && !peer.aborted && got(peer).compare(0, 17, "HTTP/1.1 200 OK\r\n") == 0,
         "events: the stream outlives the server's client");
  apiStop();
  TcpPeer refused;
  server.held.peer = &refused;
  flashing = true;
  handleEvents();
  flashing = false;
  expect(server.status == 503 && server.held.peer == &refused && !streams[0].used && !streams[1].used,
         "events: refused during an update, the server answers");
  server.held = hal::net::TcpClient();
}

// No fake telemetry: an unknown error code is null, a reading a module does not
// have is left out, and so are the AUX readings of an old big status.
static void testReadings() {
  Named module;
  module.pid = PROTO_MIDEA;
  module.neutral.valid = true;
  active = &module;
  currentClimate = "{}";
  auto in = [](const char *part) { return stateJson().s.find(part) != std::string::npos; };

  expect(in("\"error_byte\":null"), "state: error code not known");
  module.neutral.errorKnown = true;
  expect(in("\"error_byte\":0,"), "state: error code 0 once read");
  for (const char *key : {"t_inbound", "t_outbound", "t_discharge", "compressor_", "supply_volts", "outdoor_",
                          "indoor_fan", "humidity", "defrost", "filter_alert", "target_humidity", "display", "follow_me"})
    expect(!in((std::string("\"") + key).c_str()), "state: no reading, no key");
  UnitReadings &r = module.sample;
  r.coilIndoor = 28.5f;
  r.coilOutdoor = -5.0f;
  r.discharge = 39.0f;
  r.compressorHz = 56;
  r.compressorTargetHz = 0;
  r.compressorAmps = 7;
  r.supplyVolts = 251;
  r.outdoorFanRpm = 824;
  r.outdoorPowerW = 65535;
  expect(in(",\"t_inbound\":28.5,\"t_outbound\":-5.0,\"t_discharge\":39.0,\"compressor_hz\":56,"
            "\"compressor_target_hz\":0,\"compressor_amps\":7,\"supply_volts\":251,\"outdoor_fan_rpm\":824,"
            "\"outdoor_power_w\":65535,"),
         "state: the readings, half degrees kept");
  r.indoorFanTargetRpm = 840;
  r.indoorFanRpm = 832;
  r.humidity = 47;
  r.defrost = 0;
  r.filterAlert = 1;
  r.targetHumidity = 50;
  r.display = 1;
  r.followMe = 0;
  expect(in(",\"indoor_fan_target_rpm\":840,\"indoor_fan_rpm\":832,\"humidity\":47,\"defrost\":false,"
            "\"filter_alert\":true,\"target_humidity\":50,\"display\":true,\"follow_me\":false,"),
         "state: indoor fan, humidity, defrost and the status fields");

  module.pid = PROTO_AUX;
  const uint32_t poll = cfg.poll_ms;
  cfg.poll_ms = 7000;
  state.big_valid = true;
  state.big_ms = fake_ms - 21000;
  expect(in("\"inverter\":") && in("\"t_inbound\":") && in("\"t_compressor\":") && in("\"defrost\":"),
         "state: AUX readings three polls old");
  state.big_ms = fake_ms - 21001;
  expect(in("\"inverter\":null,\"ambient\":null,\"t_inbound\":null,\"t_outdoor\":null,\"t_outbound\":null,"
            "\"t_compressor\":null,\"inverter_power\":null,\"real_fan\":null,\"defrost\":null,\"error_byte\":null,"),
         "state: older ones are null");
  expect(in("\"big_age_s\":21,") && !in("\"compressor_hz\":"), "state: the age stays");
  // With the unit off the old readings are still given, in a member of their own.
  const AcState kept = state;
  state.small_valid = true;
  state.power = false;
  state.inverter = true;
  state.t_inbound = 34;
  state.t_outdoor = -7;
  state.t_outbound = 12;
  state.t_compressor = 44;
  state.inverter_power = 0;
  expect(in(",\"error_byte\":null,\"big_last\":{\"t_inbound\":34,\"t_outdoor\":-7,\"t_outbound\":12,"
            "\"t_compressor\":44,\"inverter_power\":0},"),
         "state: unit off, the last readings");
  state.inverter = false;
  expect(in("\"t_compressor\":44},"), "state: no inverter, no inverter power among them");
  state.power = true;
  expect(!in("\"big_last\""), "state: unit on, no last readings");
  state.power = false;
  state.small_valid = false;
  expect(!in("\"big_last\""), "state: power not known, no last readings");
  state.small_valid = true;
  state.big_ms = fake_ms;
  expect(!in("\"big_last\""), "state: a fresh status needs no last readings");
  state = kept;
  cfg.poll_ms = poll;
  active = nullptr;
}

// stateJson() with and without a module, AUX and another, with and without its status, in normal and safe mode.
static void dumpStates() {
  Named module;
  memset(&state, 0, sizeof(state));
  snprintf(cfg.hostname, sizeof(cfg.hostname), "a\"b");
  memset(&stats, 0x5A, sizeof(stats));
  currentClimate = longestClimate();
  cfg.poll_ms = 7000;
  state.big_ms = fake_ms;
  module.sample.coilIndoor = -5.5f;
  module.sample.compressorHz = 56;
  module.sample.outdoorPowerW = 65535;
  for (int v = 0; v < 64; v++) {
    active = v & 1 ? nullptr : &module;
    module.pid = v & 2 ? PROTO_AUX : PROTO_HAIER;
    state.small_valid = state.big_valid = v & 4;
    state.power = state.turbo = state.health = state.defrost = v & 8;
    state.setpoint = 23.5f;
    state.ambient = -3.25f;
    state.t_outdoor = -7;
    state.vlouver = 3;
    state.inverter_power = 88;
    state.big_len = 8;
    state.small_body[3] = 0xAB;
    state.big_body[2] = 9;
    ClimateState &n = module.neutral;
    n.valid = v & 16;
    n.mode = v & 8 ? CL_COOL : CL_OFF;
    n.target = v & 4 ? NAN : 21.5f;
    n.room = v & 8 ? NAN : 19.0f;
    n.outdoor = v & 2 ? NAN : -4.0f;
    n.error = 3;
    n.errorKnown = v & 8;
    gBootMode = v & 32 ? BOOT_SAFE : BOOT_NORMAL;
    ignoredPins = v & 32 ? "" : "led_pin";
    puts(stateJson().c_str());
  }
}

int main(int argc, char **argv) {
  if (argc > 2) {
    dumpStates();
    return 0;
  }
  memset(&state, 0, sizeof(state));
  state.small_valid = state.big_valid = true;
  state.setpoint = state.ambient = -100.5f;
  state.t_inbound = state.t_outdoor = state.t_outbound = state.t_compressor = -128;
  state.big_len = 25;
  cfg.poll_ms = 7000;
  state.big_ms = fake_ms;  // a fresh big status: every key of it is in the document
  memset(&stats, 0xFF, sizeof(stats));
  snprintf(cfg.hostname, sizeof(cfg.hostname), "%s", std::string(sizeof(cfg.hostname) - 1, 'h').c_str());

  Named module;
  active = &module;
  currentClimate = longestClimate();
  const String doc = stateJson();
  const std::string climate = ",\"climate\":" + longestClimate() + ",\"self_clean_schedule\":{}";
  expect(doc.s.find(climate) != std::string::npos, "state: the longest climate document is whole");
  expect(doc.s.size() > 2 && doc.s.compare(doc.s.size() - 2, 2, "}}") == 0, "state: ends with the statistics");
  expect(longestClimate().find("\"replaced_keys\":[\"target\",") != std::string::npos, "state: replaced_keys is in it");
  expect(longestClimate().find(",86,87],") != std::string::npos, "state: every unit code is in it");
  if (argc > 1) {
    FILE *f = fopen(argv[1], "w");
    expect(f && fputs(doc.c_str(), f) >= 0 && !fclose(f), "state: written for the parser");
  }

  testStreams();
  testMakeRoom();
  testLoop();
  testEvents();
  testReadings();
  const String event = String("event: state\ndata: ") + String(longestClimate().c_str()) + "\n\n";

  printf("state: %u byte /api/state, %u byte event: %d checks, %d failed\n", static_cast<unsigned>(doc.length()),
         static_cast<unsigned>(event.length()), checks, fails);
  return fails ? 1 : 0;
}
