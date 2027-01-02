// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of the cloud link (src/cloud.cpp) with a fake TLS connection, a broker model in place of the MQTT
// client (stub_cloud/PubSubClient.h), a clock the test moves and the settings and record on the flash stub. The command
// of a down/cmd message goes through apiRunCommand of src/apiv1.cpp as run.sh cuts it out.
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <Client.h>
#include <PubSubClient.h>
#include <cstdlib>
#include <new>
#include <string>
#include <vector>
#include "api_core.h"
#include "apidoc.h"
#include "cloud.h"
#include "cloud_enrol.h"
#include "cloud_id.h"
#include "cloud_public.h"
#include "cloudprefs.h"
#include "config.h"
#include "onlineprefs.h"
#include "safemode.h"
#include "web.h"
#include "hal/cloudtls.h"
#include "hal/wallclock.h"
#include "hal/esp8266/tls_budget.h"
#include "proto/protocol.h"
#include "vault_test.h"

// ------------------------------------------------------------------ allocations, counted
static size_t liveBytes = 0, peakBytes = 0;
static bool noMemory = false;
static void *grab(size_t n) {
  if (noMemory) return nullptr;
  size_t *p = static_cast<size_t *>(malloc(n + 16));
  if (!p) return nullptr;
  p[0] = n;
  liveBytes += n;
  if (liveBytes > peakBytes) peakBytes = liveBytes;
  return p + 2;
}
static void release(void *q) {
  if (!q) return;
  size_t *p = static_cast<size_t *>(q) - 2;
  liveBytes -= p[0];
  free(p);
}
void *operator new(size_t n) { return grab(n); }
void *operator new[](size_t n) { return grab(n); }
void *operator new(size_t n, const std::nothrow_t &) noexcept { return grab(n); }
void *operator new[](size_t n, const std::nothrow_t &) noexcept { return grab(n); }
void operator delete(void *p) noexcept { release(p); }
void operator delete[](void *p) noexcept { release(p); }
void operator delete(void *p, size_t) noexcept { release(p); }
void operator delete[](void *p, size_t) noexcept { release(p); }
void operator delete(void *p, const std::nothrow_t &) noexcept { release(p); }
void operator delete[](void *p, const std::nothrow_t &) noexcept { release(p); }

// ------------------------------------------------------------------ the chip and the rest of the firmware
uint32_t fake_ms = 1000;
EspStub ESP;
WiFiStub WiFi;
BootMode gBootMode = BOOT_NORMAL;
void delay(uint32_t ms) { fake_ms += ms; }
void diagFeed() {}

static bool flashing = false, jobRuns = false, bridge = false, unitBusy = false;
static uint32_t crashes = 0;
static int mqttBegins = 0;
bool flashWriteActive() { return flashing; }
bool onlineBusy() { return jobRuns; }
bool onlineActive() { return false; }
bool bridgeClientConnected() { return bridge; }
bool bridgeEnginePaused() { return false; }
uint32_t safeModeCrashCount() { return crashes; }
void mqttBegin() { mqttBegins++; }
void mqttPublishStateSoon() {}
bool detectRunning() { return false; }

// ------------------------------------------------------------------ a unit
struct Unit : AcProtocol {
  ClimateState climate{};
  int applied = 0;
  uint16_t lastSeq = 0;
  bool canClean = false;
  int cleans = 0;
  bool startSelfClean(String &err) override {
    if (!canClean) return AcProtocol::startSelfClean(err);
    cleans++;
    return true;
  }
  ProtoId id() const override { return PROTO_AUX; }
  const char *name() const override { return "test"; }
  LineSettings line() const override { return LineSettings{}; }
  void begin() override {}
  void end() override {}
  void loop() override {}
  bool linkUp() const override { return true; }
  bool busy() const override { return unitBusy; }
  void numbered(uint16_t seq) override { lastSeq = seq; }
  uint16_t unfinished() const override { return 0; }
  KeyMask failedKeys() const override { return 0; }
  const ClimateState &state() const override { return climate; }
  uint32_t caps() const override { return 0; }
  void targetRange(ClMode, float &lo, float &hi) const override { lo = 16; hi = 30; }
  bool powerDirect() const override { return true; }
  bool apply(const ClimateCommand &, String &) override { applied++; return true; }
  void extrasJson(String &out) const override { out = "{}"; }
  bool applyExtra(const String &, const String &, String &err) override { err = "no such setting"; return false; }
  size_t probe(uint8_t *, size_t) const override { return 0; }
  bool frameSeen() const override { return true; }
  void setListenOnly(bool) override {}
  void setPaused(bool) override {}
  uint32_t trafficCount() const override { return 0; }
};
static Unit unit;
AcProtocol *protoActive() { return &unit; }
KeyMask protoDroppedKeys(KeyMask *replaced) {
  if (replaced) *replaced = 0;
  return 0;
}
AcProtocol *apiProtocol() { return &unit; }
static int stateBuilds = 0;
static std::string stateText = "{\"mode\":\"cool\"}";
String climateJson() {
  stateBuilds++;
  return String(stateText.c_str());
}

// What apiv1.cpp has beside the functions run.sh cuts out.
static struct { void userCommand(bool, bool) {} } scheduler;
static auto &cleanScheduler() { return scheduler; }
static char lastError[64] = "";
static CommandSeq commandSeq;
static FailedKeys failedSettings;
static int lastMode = -1;
static ProtoId lastModeOf = PROTO_NONE;
#include "msb_command.inc"
#include "msb_run.inc"

// ------------------------------------------------------------------ the TLS connection
struct FakeTls : Client {
  bool open = false, mfln = true;
  std::string sent, answer;
  size_t at = 0;
  int available() override { return static_cast<int>(answer.size() - at); }
  int read(uint8_t *to, size_t n) override {
    const size_t left = answer.size() - at, take_ = n < left ? n : left;
    memcpy(to, answer.data() + at, take_);
    at += take_;
    return static_cast<int>(take_);
  }
  size_t write(const uint8_t *data, size_t n) override {
    sent.append(reinterpret_cast<const char *>(data), n);
    return n;
  }
  uint8_t connected() override { return open && at < answer.size(); }
};
static FakeTls tls;
static struct {
  bool reachable = true, handshakeFails = false, noMemory = false;  // noMemory: refused before the server is asked for
  int tlsError = 62;  // the library's number of a failed handshake
  const char *noRoom = nullptr;
  int opens = 0, aborts = 0, closes = 0;
  uint16_t port = 0;
  std::string name;
  std::vector<uint8_t> key;
  uint32_t need = 0;
  std::string answer;  // of the sign-up port
} wire;

namespace hal::cloudtls {
const char *roomError(uint32_t dramNeed) {
  wire.need = dramNeed;
  return wire.noRoom;
}
Client *open(const char *name, uint16_t port, const uint8_t *der, size_t len, uint8_t *, bool *handshake, int *error) {
  wire.opens++;
  wire.name = name;
  wire.port = port;
  wire.key.assign(der, der + len);
  if (handshake) *handshake = wire.handshakeFails;
  if (error) *error = wire.handshakeFails ? wire.tlsError : 0;
  if (wire.noMemory) {
    if (handshake) *handshake = false;
    if (error) *error = -1000;
    return nullptr;
  }
  if (!wire.reachable || wire.handshakeFails) return nullptr;
  tls.open = true;
  tls.sent.clear();
  tls.answer = port == CLOUD_PUBLIC_ENROL_PORT || port == 1884 ? wire.answer : "";  // the two sign-up ports used here
  tls.at = 0;
  return &tls;
}
bool mflnOk() { return tls.mfln; }
void close() { wire.closes++; tls.open = false; }
void abort() { wire.aborts++; tls.open = false; }
}

// ------------------------------------------------------------------ helpers
static const char MAC_NAME[] = "ac44247c261f2c6395b02153775a6172";  // the name cloud_id.cpp makes of the MAC
// The random login name the dongle stores.
static std::string idName() {
  CloudRecord r;
  CloudIdent i;
  cloudPrefsLoad(r, nullptr, &i);
  char out[33];
  cloudHex(i.id, CLOUD_ID_BYTES, out);
  return cloudIdentPresent(i) ? out : "";
}
// The topics of the connection the broker took last.
static std::string UP() { return "msb/d/" + broker.user + "/up/"; }
static std::string DOWN() { return "msb/d/" + broker.user + "/down/"; }

static void pass(uint32_t ms = 10) {
  fake_ms += ms;
  cloudLoop();
}
static void passes(int n, uint32_t ms = 10) {
  for (int i = 0; i < n; i++) pass(ms);
}
static int act(const char *action, const char *line = "") {
  std::string error;
  return cloudAction(action, line, error);
}
static std::string field(const char *name) {
  const String doc = cloudDocument();
  std::vector<JsonField> fields;
  std::string err;
  expect(apiParseObject(doc.c_str(), fields, err), "the document is one JSON object");
  for (const JsonField &f : fields)
    if (f.key == name) return f.value;
  expect(false, name);
  return "";
}
static std::string status() { return field("status"); }
// Every field of GET /api/cloud is there in every state (design 7.1).
static void allFields() {
  for (const char *name : {"on", "source", "server", "connected", "status", "key", "linked", "account", "net_changed",
                           "linking", "last_error", "tls_error"})
    field(name);
}
static bool published(const std::string &what) {
  for (const std::string &p : broker.published)
    if (p == what) return true;
  return false;
}
static size_t count(const std::string &topic) {
  size_t n = 0;
  for (const std::string &p : broker.published) n += !p.compare(0, topic.size() + 1, topic + " ");
  return n;
}
static void down(const char *kind, const std::string &text) { broker.incoming.push_back({DOWN() + kind, text}); }
static CloudRecord record() {
  CloudRecord r;
  cloudPrefsLoad(r);
  return r;
}
// The part of a waiting link line, all zero where none waits.
static CloudLinking waiting() {
  CloudRecord r;
  CloudLinking l;
  cloudPrefsLoad(r, &l);
  return l;
}
// The flash sector of the copy in force.
static uint32_t inForce() {
  uint32_t a, b;
  memcpy(&a, at(0x3F9000) + offsetof(CloudRecord, generation), 4);
  memcpy(&b, at(0x3FA000) + offsetof(CloudRecord, generation), 4);
  if (memcmp(at(0x3F9000), "MSBC", 4)) a = 0;
  if (memcmp(at(0x3FA000), "MSBC", 4)) b = 0;
  return a > b ? 0x3F9 : 0x3FA;
}
static std::string hex(const uint8_t *p) {
  char out[65];
  cloudHex(p, 32, out);
  return out;
}
static std::string http(const std::string &body) {
  return "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
}
static const char WAITING[] = "{\"state\":\"waiting\"}";
static const char DONE[] = "{\"state\":\"done\",\"account\":\"owner\"}";
static std::string refusal(const char *reason) {
  return http(std::string("{\"state\":\"refused\",\"reason\":\"") + reason + "\"}");
}

// ------------------------------------------------------------------ link lines
static std::string base64(const uint8_t *p) {
  static const char A[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string s;
  uint32_t bits = 0;
  int held = 0;
  for (int i = 0; i < 91; i++) {
    bits = bits << 8 | p[i];
    held += 8;
    while (held >= 6) {
      held -= 6;
      s += A[(bits >> held) & 63];
    }
  }
  s += A[(bits << (6 - held)) & 63];
  return s + "==";
}
static const char TOKEN[] = "AAAQEAYEAUDAOCAJBIFQYDIOB4";
// The line of the build's public server, and of a server of one's own (its key: the build's spare, any P-256 key does).
static std::string publicLine() {
  return "msb2;cloud.example.invalid;8883;8884;" + base64(CLOUD_PUBLIC_KEY) + ";" + base64(CLOUD_PUBLIC_SPARE) + ";" + TOKEN;
}
static std::string ownLine() {
  return "msb2;own.example.invalid;1883;1884;" + base64(CLOUD_PUBLIC_SPARE) + ";;" + TOKEN;
}

// Gives back what the fakes of this test hold, so that what stays allocated is the link's.
static void quiet() {
  broker = FakeBroker();
  tls.sent = std::string();
  tls.answer = std::string();
  tls.at = 0;
  wire.name = std::string();
  wire.key = std::vector<uint8_t>();
  wire.answer = std::string();
}

// A new dongle on the network "home", booted at second 1, the link off.
static void boot() {
  act("off");
  fake_ms = 1000;
  blank();
  cloudPrefsAllow();
  configHoldWrites(false);
  configDefaults(cfg);
  strcpy(cfg.wifi_ssid, "home");
  strcpy(cfg.hostname, "dongle");
  WiFi.connected = true;
  gBootMode = BOOT_NORMAL;
  flashing = jobRuns = bridge = unitBusy = false;
  crashes = 0;
  mqttBegins = 0;
  ESP.freeNow = 40000;
  ESP.maxBlock = 30000;
  ESP.randomStep = 0x01020304;
  wire = {};
  tls = FakeTls();
  broker = FakeBroker();
  stateText = "{\"mode\":\"cool\"}";
  cloudPause();
  cloudBegin();
}

static int link(const std::string &line) { return act("link", line.c_str()); }

// Linked to "owner" on the public server and connected.
static void linkUp() {
  boot();
  link(publicLine());
  wire.answer = http(DONE);
  passes(10);
}

// The next attempt is made at the second asked for and not before.
static bool attemptAfter(uint32_t atLeast, uint32_t atMost) {
  const int opens = wire.opens;
  uint32_t waited = 0;
  while (wire.opens == opens && waited <= atMost + 1000) {
    pass(500);
    waited += 500;
  }
  return wire.opens > opens && waited >= atLeast && waited <= atMost + 500;
}

// ------------------------------------------------------------------ tests
// The room asked for before "caps" is published holds the largest one: the tests of the modules keep every capability
// document within API_CAPABILITIES_RESERVE, and test_state.cpp the longest state document within CLOUD_DOC. 8192 is
// the most the server takes.
static_assert(API_CAPABILITIES_RESERVE <= tlsbudget::CLOUD_DOC && tlsbudget::CLOUD_DOC <= 8192, "the documents");
static const char NOT_LINKED[] = "not linked: paste a line from your website's Add a dongle";
static const char REFUSED_LINE[] = "This line was already used or is older than 30 minutes: press Add a dongle again";

static void offAndLink() {
  boot();
  passes(100, 1000);
  expect(status() == "off" && field("source") == "public" && field("server") == "cloud.example.invalid" &&
             field("on") == "false" && field("key") == "false" && field("linking") == "false" && !wire.opens,
         "off: no attempt");
  allFields();
  act("on");
  passes(10, 1000);
  expect(status() == NOT_LINKED && !wire.opens && mqttBegins == 1, "on without a line: no attempt");
  expect(act("newkey") == 400 && act("line") == 400 && act("public") == 400, "the former actions are unknown");

  boot();
  gBootMode = BOOT_SAFE;
  std::string error;
  expect(cloudAction("link", publicLine().c_str(), error) == 409 && !error.empty(), "no linking in safe mode");
  boot();
  memset(at(0x3F9000), 0, 4096);
  memcpy(at(0x3F9000), "MSBC", 4);
  expect(act("on") == 409 && status() == "the cloud record cannot be read" && field("source") == "none" &&
             field("server") == "",
         "a record that cannot be read");
  allFields();
  expect(link(publicLine()) == 200 && field("source") == "public", "a line makes a new one");

  boot();
  expect(link(publicLine()) == 200 && field("on") == "true" && mqttBegins == 1, "a line turns the link on");
  expect(field("linking") == "true" && field("key") == "true" && status() == "linking" && field("linked") == "false",
         "and waits for the server");
  allFields();
  CloudRecord r = record();
  expect((r.flags & CLOUD_F_PENDING) && (r.flags & CLOUD_F_TOKEN) && !(r.flags & (CLOUD_F_SECRET | CLOUD_F_NEXT)) &&
             !strcmp(r.ssid, "home") && waiting().token[15] == 15,
         "the pending secret, the token and the network name are stored");
  expect(act("what") == 400, "an unknown action");
  noMemory = true;
  const String none = cloudDocument();
  noMemory = false;
  expect(!none.length(), "no document without the memory for it");
}

static void linking() {
  boot();
  link(publicLine());
  wire.answer = http(WAITING);
  pass();
  CloudRecord r = record();
  char want[CLOUD_ENROL_MAX];
  const size_t n = cloudEnrolRequest(want, sizeof(want), "cloud.example.invalid", idName().c_str(), r.pending, TOKEN);
  expect(wire.port == CLOUD_PUBLIC_ENROL_PORT && wire.name == "cloud.example.invalid" &&
             !memcmp(wire.key.data(), CLOUD_PUBLIC_KEY, 91) && tls.sent == std::string(want, n) && !broker.connects,
         "the request goes to the sign-up port, and no MQTT connection is made");
  expect(wire.need == tlsbudget::SPARE + tlsbudget::CLOUD_HELD_DRAM, "the gate before the attempt");
  expect(attemptAfter(15000, 15500), "15 s after waiting");
  for (const char *other : {"HTTP/1.1 429 Too Many Requests\r\n\r\n", "HTTP/1.1 503 Service Unavailable\r\n\r\n"}) {
    wire.answer = other;
    expect(attemptAfter(0, 16000) && field("linking") == "true", "429 and 5xx are asked again");
  }
  wire.answer = "";
  attemptAfter(0, 16000);
  expect(field("linking") == "true" && field("last_error") == "", "no answer of a reached server: not the network");
  wire.reachable = false;
  attemptAfter(0, 130000);
  const std::string blocked = "cannot reach cloud.example.invalid port 8884: the network here may block it";
  expect(field("last_error") == blocked && status() == blocked && field("tls_error") == "0", "no TCP connection");
  wire.reachable = true;
  wire.handshakeFails = true;
  attemptAfter(0, 130000);
  const std::string tlsFailed = "secure connection to cloud.example.invalid port 8884 failed (error 62)";
  expect(field("last_error") == tlsFailed && status() == tlsFailed && field("tls_error") == "62",
         "a failed handshake with its number");
  attemptAfter(0, 130000);
  expect(!memcmp(wire.key.data(), CLOUD_PUBLIC_SPARE, 91), "a named failure: the spare at the next attempt");
  wire.tlsError = 0;
  attemptAfter(0, 130000);
  const std::vector<uint8_t> last = wire.key;
  attemptAfter(0, 130000);
  expect(field("last_error") == "secure connection to cloud.example.invalid port 8884 failed (error 0)" &&
             wire.key == last,
         "a failure without a number: the same key");
  allFields();
  wire.handshakeFails = false;
  wire.noMemory = true;  // cloudtls.h: found before the server is asked for, so *handshake is false
  attemptAfter(0, 130000);
  expect(status() == "not enough free memory" && field("last_error") == "" && field("tls_error") == "0",
         "refused memory is told as that, not as a failed handshake or a blocked network");
  attemptAfter(0, 130000);
  expect(wire.key == last, "and does not change the key");
  wire.noMemory = false;
  wire.answer = http(DONE);
  attemptAfter(0, 130000);
  passes(10);
  CloudRecord done = record();
  expect((done.flags & CLOUD_F_SECRET) && (done.flags & CLOUD_F_LINKED) &&
             !(done.flags & (CLOUD_F_PENDING | CLOUD_F_TOKEN)) && hex(done.secret) == hex(r.pending) &&
             !strcmp(done.account, "owner") && !waiting().token[15],
         "done: the pending secret is the secret, the token is gone");
  expect(field("linking") == "false" && field("account") == "owner" && field("linked") == "true" &&
             status() == "connected" && field("connected") == "true" && field("last_error") == "" &&
             field("tls_error") == "0",
         "and the link is up");
  allFields();

  // A restart goes on linking.
  boot();
  link(publicLine());
  cloudBegin();
  expect(field("linking") == "true", "still waiting after a restart");
  wire.answer = http(DONE);
  passes(10);
  expect(status() == "connected", "and linked");

  // "done" that cannot be stored is asked for again.
  boot();
  link(publicLine());
  wire.answer = http(DONE);
  fakeFlash.writeFails = true;
  pass();
  expect(field("linking") == "true" && (record().flags & CLOUD_F_TOKEN), "not stored: still waiting");
  fakeFlash.writeFails = false;
  expect(attemptAfter(0, 16000), "asked again");
  passes(5);
  expect(status() == "connected", "then linked");

  // A line that cannot be stored: refused, the old record stays.
  linkUp();
  const std::string secret = hex(record().secret);
  fakeFlash.writeFails = true;
  std::string error;
  expect(cloudAction("link", ownLine().c_str(), error) == 409 && error == "the cloud record cannot be written",
         "a failed write is said");
  fakeFlash.writeFails = false;
  expect(hex(record().secret) == secret && !(record().flags & (CLOUD_F_TOKEN | CLOUD_F_NEXT)), "the old record");
}

static void refusedLines() {
  for (const char *reason : {"used", "expired", "unknown", "busy"}) {
    boot();
    link(publicLine());
    wire.answer = refusal(reason);
    broker.answer = MQTT_CONNECT_BAD_CREDENTIALS;  // the server has not taken the secret
    passes(3);
    const bool busy_ = !strcmp(reason, "busy");
    expect(field("linking") == "false" &&
               field("last_error") == (busy_ ? "The server could not link the dongle now: see the website, then paste "
                                               "the line again"
                                             : REFUSED_LINE) &&
               !(record().flags & (CLOUD_F_PENDING | CLOUD_F_TOKEN)),
           reason);
    const int opens = wire.opens;
    passes(100, 60000);
    expect(wire.opens == opens, "and it asks no more");
  }
  // A linked dongle keeps its link.
  linkUp();
  const std::string old = hex(record().secret);
  link(publicLine());
  CloudRecord r = record();
  const std::string refusedSecret = hex(r.pending);
  expect(hex(r.secret) == old && (r.flags & CLOUD_F_LINKED) && !strcmp(r.account, "owner") &&
             hex(r.pending) != old && field("account") == "owner",
         "a new line for the same server changes only the pending secret and the token");
  wire.answer = refusal("used");
  broker.answer = MQTT_CONNECT_BAD_CREDENTIALS;
  passes(2);
  expect(broker.pass == refusedSecret && !(record().flags & (CLOUD_F_PENDING | CLOUD_F_TOKEN)),
         "refused: the pending secret is tried, and dropped when the broker refuses it");
  broker.answer = 0;
  passes(5, 1000);
  expect(broker.pass == old && status() == "connected" && field("last_error") == REFUSED_LINE,
         "the old link is back and the refusal is shown");

  // The server has bound the dongle and its web app restarted: it no longer knows the line, the broker takes the secret.
  boot();
  link(publicLine());
  const std::string bound = hex(record().pending);
  wire.answer = refusal("unknown");
  passes(5);
  expect(broker.pass == bound && hex(record().secret) == bound && (record().flags & CLOUD_F_SECRET) &&
             (record().flags & CLOUD_F_LINKED) && !(record().flags & CLOUD_F_PENDING) && status() == "connected" &&
             field("last_error") == "",
         "refused and yet taken: the secret is kept");
}

static void sameLineAgain() {
  // While the server links with it: the same secret, on the record's server and on another one.
  for (const bool own : {false, true}) {
    linkUp();
    const std::string line = own ? ownLine() : publicLine();
    link(line);
    wire.answer = http(WAITING);
    passes(2);
    const std::string secret = own ? hex(waiting().secret) : hex(record().pending);
    expect(link(line) == 200, "the same line again");
    passes(2);
    expect((own ? hex(waiting().secret) : hex(record().pending)) == secret &&
               tls.sent.find(secret) != std::string::npos,
           "keeps its secret");
    wire.answer = http(DONE);
    attemptAfter(0, 16000);
    passes(5);
    expect(hex(record().secret) == secret && status() == "connected", "which the server then has");
  }
  // Another token, or the same token for another server, is another line.
  boot();
  link(publicLine());
  const std::string first = hex(record().pending);
  std::string other = publicLine();
  other[other.size() - 2] = 'C';
  expect(link(other) == 200 && hex(record().pending) != first, "another token: a new secret");
  link(ownLine());
  const std::string there = hex(waiting().secret);
  std::string moved = ownLine();
  moved.replace(moved.find(";1884;"), 6, ";1885;");
  expect(link(moved) == 200 && hex(waiting().secret) != there, "another server: a new secret");
  // After the line has ended the same text is a new one.
  boot();
  link(publicLine());
  const std::string before = hex(record().pending);
  act("cancel");
  link(publicLine());
  expect(hex(record().pending) != before, "after a cancel: a new secret");
}

static void failedWrites() {
  for (const char *action : {"cancel", "off"}) {
    linkUp();
    link(publicLine());
    fakeFlash.writeFails = true;
    std::string error;
    expect(cloudAction(action, "", error) == 409 && error == "the cloud record cannot be written", action);
    expect(field("linking") == "true" && field("on") == "true" && (record().flags & CLOUD_F_TOKEN),
           "the line still waits, as after a restart");
    fakeFlash.writeFails = false;
    expect(act(action) == 200 && field("linking") == "false" && !(record().flags & CLOUD_F_TOKEN), "then it ends");
  }

  // The line is stored but the switch cannot be: the request is refused and no line is left.
  boot();
  fakeFlash.eraseFailSector = 0x3F8;
  expect(link(publicLine()) == 409, "the switch cannot be written");
  fakeFlash.eraseFailSector = -1;
  expect(!(record().flags & CLOUD_F_TOKEN) && field("linking") == "false", "no stored line");
  cloudBegin();
  expect(field("linking") == "false", "none after a restart");

  // Secrets of another network are written over twice; the second write fails: the same.
  linkUp();
  cloudPause();
  strcpy(cfg.wifi_ssid, "cafe");
  fakeFlash.eraseFailSector = inForce();
  fakeFlash.eraseFailOnce = true;
  expect(link(publicLine()) == 409 && fakeFlash.eraseFailSector == -1, "the second save fails");
  fakeFlash.eraseFailOnce = false;
  expect(!(record().flags & CLOUD_F_TOKEN) && field("linking") == "false", "no stored line either");

  // A move to another server whose second save fails: the first one counts.
  linkUp();
  link(ownLine());
  const std::string next = hex(waiting().secret);
  wire.answer = http(DONE);
  fakeFlash.eraseFailSector = inForce();
  pass();
  fakeFlash.eraseFailSector = -1;
  expect(field("linking") == "false" && field("source") == "own" && hex(record().secret) == next &&
             !(record().flags & (CLOUD_F_TOKEN | CLOUD_F_NEXT)),
         "moved");
  passes(5);
  expect(status() == "connected" && wire.name == "own.example.invalid", "and connected there");
}

static void badLines() {
  linkUp();
  const std::string before = hex(record().secret);
  const Bytes a = sector(0x3F9000), b = sector(0x3FA000);
  for (const std::string &bad : {std::string("msb2;no"), std::string("msb1;a.invalid;1;2;x"),
                                 publicLine().substr(0, publicLine().size() - 3), std::string()})
    expect(link(bad) == 400, "a line that does not parse");
  pass();
  expect(sector(0x3F9000) == a && sector(0x3FA000) == b && hex(record().secret) == before && status() == "connected",
         "a bad paste changes nothing");
}

static void otherServer() {
  linkUp();
  const std::string old = hex(record().secret);
  expect(link(ownLine()) == 200, "a line of another server");
  CloudRecord r = record();
  expect(!(r.flags & CLOUD_F_OWN) && (r.flags & CLOUD_F_NEXT) && (r.flags & CLOUD_F_LINKED) && hex(r.secret) == old &&
             !strcmp(r.account, "owner") && !strcmp(waiting().server, "own.example.invalid"),
         "the old record stays until done");
  expect(field("server") == "own.example.invalid" && field("source") == "own" && field("linked") == "false" &&
             field("account") == "",
         "the page shows the new server, not the old account");
  wire.answer = http(WAITING);
  pass();
  expect(wire.name == "own.example.invalid" && wire.port == 1884 && !memcmp(wire.key.data(), CLOUD_PUBLIC_SPARE, 91) &&
             tls.sent.find(hex(waiting().secret)) != std::string::npos && tls.sent.find(old) == std::string::npos,
         "its name, port, key and new secret");
  wire.answer = refusal("expired");
  attemptAfter(0, 16000);
  passes(5);
  expect(wire.name == "cloud.example.invalid" && broker.pass == old && status() == "connected" &&
             !(record().flags & (CLOUD_F_NEXT | CLOUD_F_TOKEN)),
         "refused: the old link is used again");

  link(ownLine());
  const std::string next = hex(waiting().secret);
  wire.answer = http(DONE);
  passes(10);
  r = record();
  expect((r.flags & CLOUD_F_OWN) && !(r.flags & (CLOUD_F_NEXT | CLOUD_F_TOKEN)) && hex(r.secret) == next &&
             !strcmp(r.server, "own.example.invalid") && r.brokerPort == 1883 && r.enrolPort == 1884,
         "done: the record takes the new server");
  expect(wire.name == "own.example.invalid" && broker.pass == next && status() == "connected", "and connects to it");
  uint8_t raw[32];
  for (int i = 0; i < 32; i++) raw[i] = static_cast<uint8_t>(strtol(old.substr(2 * i, 2).c_str(), nullptr, 16));
  for (uint32_t base : {0x3F9000u, 0x3FA000u})
    expect(memcmp(at(base) + offsetof(CloudRecord, secret), raw, 32), "no copy keeps the former server's secret");

  // Back to the public server, the line naming its spare as main key (after a key change); and a line with the public
  // name but another key is a server of its own.
  const std::string rotated = "msb2;cloud.example.invalid;8883;8884;" + base64(CLOUD_PUBLIC_SPARE) + ";;" + TOKEN;
  expect(link(rotated) == 200 && field("source") == "public", "the spare as main key names the public server");
  std::vector<uint8_t> other(CLOUD_PUBLIC_KEY, CLOUD_PUBLIC_KEY + 91);
  other[90] ^= 1;
  expect(link("msb2;cloud.example.invalid;8883;8884;" + base64(other.data()) + ";;" + TOKEN) == 200 &&
             field("source") == "own",
         "another key under the public name is an own server");
}

// The retained online flag: will and "1", nothing else; and the way back for a broker that takes no retained message.
static void retainedOnline() {
  linkUp();
  expect(broker.willRetain && broker.willTopic == UP() + "online" && broker.willMessage == "0" && broker.wills.size() == 1,
         "the will is retained");
  expect(broker.kept.size() == 1 && broker.kept[0] == UP() + "online 1", "and the 1, and nothing else");
  expect(count(UP() + "hello") == 1 && count(UP() + "caps") == 1 && count(UP() + "state") == 1,
         "hello, caps and state go by the shared publisher, not retained");

  boot();  // resets the broker model
  broker.takesRetain = false;
  link(publicLine());
  wire.answer = http(DONE);
  passes(10);
  expect(status() == "connected" && broker.connects == 2 && broker.wills.size() == 2 && broker.wills[0] &&
             !broker.wills[1],
         "a retained will refused: once more at once, without retain");
  expect(!broker.willRetain && broker.willMessage == "0" && broker.kept.empty() && published(UP() + "online 1"),
         "the 1 is sent, not retained either");

  // Bad credentials are no reason to try again without retain.
  linkUp();
  broker.answer = MQTT_CONNECT_BAD_CREDENTIALS;
  broker.wills.clear();
  broker.alive = false;
  passes(1);
  passes(1, 30000);
  expect(broker.wills.size() == 1 && broker.wills[0], "bad credentials: one connect");
  broker.answer = 0;

  // "Not authorized" may be a rule against the retained will alone: the plain connect decides.
  linkUp();
  broker.answer = MQTT_CONNECT_UNAUTHORIZED;
  broker.wills.clear();
  broker.alive = false;
  passes(1);
  passes(1, 30000);
  expect(broker.wills.size() == 2 && broker.wills[0] && !broker.wills[1], "unauthorized: once more without retain");
  broker.answer = 0;
}

// A broker that answers "not authorized" to a retained will takes the plain one: nothing counts against the login.
static void retainedWillForbidden() {
  boot();
  broker.forbidsRetainedWill = true;
  link(publicLine());
  wire.answer = http(DONE);
  passes(10);
  expect(status() == "connected" && broker.wills.size() == 2 && broker.wills[0] && !broker.wills[1],
         "the retained will refused with 5: connected without it");
  expect((record().flags & CLOUD_F_LINKED) && (record().flags & CLOUD_F_SECRET) &&
             !(record().flags & CLOUD_F_PENDING) && broker.pass == hex(record().secret),
         "nothing pending, the account kept");
  for (int i = 0; i < 4; i++) {
    broker.alive = false;
    pass();
    attemptAfter(0, 60000);
    passes(5);
  }
  expect((record().flags & CLOUD_F_LINKED) && status() == "connected", "again and again: the account stays");
  broker.forbidsRetainedWill = false;
}

// Whether the record still held a pending secret as each CONNECT left, and what else the test wants done then.
static std::vector<bool> pendingAtConnect;
static bool failSecondHandshake;
static void seeConnect(bool) {
  pendingAtConnect.push_back(record().flags & CLOUD_F_PENDING);
  if (failSecondHandshake) wire.handshakeFails = true;  // of the connection that would follow this one
}

// A line whose "done" never arrives: the server has bound the dongle, the line runs out, and the first login with the
// pending secret meets a broker that refuses a retained will with 5.
static void lostDone() {
  boot();
  broker.forbidsRetainedWill = true;
  link(publicLine());
  wire.answer = "";
  passes(3, 20000);
  expect(!broker.connects && (record().flags & CLOUD_F_PENDING) && (record().flags & CLOUD_F_TOKEN),
         "no answer: still linking, no login yet");
  pendingAtConnect.clear();
  broker.onConnect = seeConnect;
}

static void pendingSecretPlainConnect() {
  failSecondHandshake = false;
  lostDone();
  const std::string secret = hex(record().pending);
  pass(31UL * 60 * 1000);
  passes(10, 1000);
  expect(pendingAtConnect.size() == 2 && pendingAtConnect[0] && pendingAtConnect[1],
         "both CONNECTs leave with the secret still pending");
  expect(status() == "connected" && broker.wills.size() == 2 && broker.wills[0] && !broker.wills[1],
         "retained refused with 5, plain taken");
  expect(!(record().flags & (CLOUD_F_PENDING | CLOUD_F_TOKEN)) && (record().flags & CLOUD_F_SECRET) &&
             (record().flags & CLOUD_F_LINKED) && hex(record().secret) == secret && broker.pass == secret,
         "promoted by the login itself");
}

static void pendingSecretSecondHandshakeFails() {
  failSecondHandshake = true;
  lostDone();
  const std::string secret = hex(record().pending);
  pass(31UL * 60 * 1000);
  passes(5, 1000);
  expect(broker.connects == 1 && wire.handshakeFails && status() != "connected", "no second connection");
  expect((record().flags & CLOUD_F_PENDING) && hex(record().pending) == secret, "the pending secret stays");
  failSecondHandshake = false;
  wire.handshakeFails = false;
  passes(40, 30000);
  expect(status() == "connected" && !(record().flags & CLOUD_F_PENDING) && hex(record().secret) == secret,
         "and is taken at a later attempt");
  expect(pendingAtConnect.size() == 3 && pendingAtConnect[1], "which left with it pending");
}

// No memory for the client's buffer: no second handshake, the usual wait.
static void noClientBuffer() {
  linkUp();
  const int opens = wire.opens, connects = broker.connects;
  broker.noBuffer = true;
  broker.alive = false;
  pass();
  expect(attemptAfter(0, 60000), "the next attempt");
  expect(wire.opens == opens + 1 && broker.connects == connects && status() == "not enough free memory",
         "one handshake, no CONNECT, told as memory");
  broker.noBuffer = false;
  expect(attemptAfter(4000, 100000), "and it tries again after the wait");
  passes(5);
  expect(status() == "connected", "connected once there is memory");
}

static void messages() {
  linkUp();
  expect(broker.user == idName() && idName() != MAC_NAME && broker.pass == hex(record().secret) && broker.willTopic == UP() + "online" &&
             broker.willMessage == "0" && broker.filter == DOWN() + "#" && broker.keepAlive == 30 &&
             broker.socketTimeout == 2 && broker.buffer == 512,
         "how it logs in");
  expect(broker.published.size() == 4 && broker.published[0] == UP() + "online 1" &&
             broker.published[1] == UP() + "hello {\"proto\":1,\"fw\":\"2.5.0-rc2\",\"name\":\"dongle\"}" &&
             broker.published[2] == UP() + "caps " + apiCapabilities() &&
             broker.published[3] == UP() + "state {\"mode\":\"cool\"}",
         "online, hello, caps and state");

  broker.published.clear();
  down("cmd", "{\"ref\":\"a1\",\"power\":true}");
  down("cmd", "{\"ref\":\"a2\",\"fan\":\"nope\"}");
  down("cmd", "{\"ref\":\"a3\",\"bogus\":\"1\"}");
  passes(3);
  expect(published(UP() + "result {\"ref\":\"a1\",\"status\":200,\"seq\":2}"), "a command taken");
  expect(published(UP() + "result {\"ref\":\"a2\",\"status\":400,\"error\":\"bad fan\"}"), "one not understood");
  expect(published(UP() + "result {\"ref\":\"a3\",\"status\":409,\"error\":\"no such setting\"}"), "one refused");
  down("cmd", "{\"ref\":\"a4\",\"power\":true}");
  down("cmd", "{\"ref\":\"a5\",\"power\":true}");
  down("cmd", "{\"ref\":\"a6\",\"power\":true}");
  passes(3);
  expect(published(UP() + "result {\"ref\":\"a5\",\"status\":200,\"seq\":4}") &&
             published(UP() + "result {\"ref\":\"a6\",\"status\":429,\"error\":\"too many commands\"}"),
         "a burst of 5, then 429; the numbers go on");
  pass(1000);
  broker.published.clear();
  down("cmd", "{\"ref\":\"a7\",\"power\":true}");
  pass();
  expect(published(UP() + "result {\"ref\":\"a7\",\"status\":200,\"seq\":5}"), "one a second");

  passes(5, 1000);
  broker.published.clear();
  const int applied = unit.applied;
  down("cmd", "{\"ref\":\"bad ref\",\"power\":true}");
  down("cmd", "{\"power\":true}");
  down("cmd", "{\"ref\":\"long\",\"pad\":\"" + std::string(400, 'x') + "\"}");
  down("reboot", "{}");
  down("link", "{\"other\":1}");
  down("watch", "nonsense");
  broker.incoming.push_back({"msb/d/0000/down/cmd", "{\"ref\":\"a8\",\"power\":true}"});
  passes(10);
  expect(unit.applied == applied && !count(UP() + "result") && status() == "connected", "what it does not know is ignored");

  broker.published.clear();
  down("hello", "{}");
  passes(5);
  expect(count(UP() + "hello") == 1 && count(UP() + "caps") == 1 && count(UP() + "state") == 1, "down/hello");

  down("link", "{\"account\":\"someone\"}");
  pass();
  expect(field("account") == "someone", "down/link names the account");

  // clean_start over the cloud link: the same way as POST /api/v1/command.
  passes(5, 1000);
  broker.published.clear();
  down("cmd", "{\"ref\":\"c1\",\"clean_start\":true}");
  down("cmd", "{\"ref\":\"c2\",\"clean_start\":true,\"power\":true}");
  passes(3);
  expect(published(UP() + "result {\"ref\":\"c1\",\"status\":409,\"error\":\"not supported\"}") && !unit.cleans,
         "a unit without self clean");
  expect(published(UP() + "result {\"ref\":\"c2\",\"status\":400,\"error\":\"clean_start only alone\"}"),
         "not with another key");
  unit.canClean = true;
  down("cmd", "{\"ref\":\"c3\",\"clean_start\":true}");
  passes(3);
  expect(published(UP() + "result {\"ref\":\"c3\",\"status\":200,\"seq\":6}") && unit.cleans == 1, "started");
  unit.canClean = false;
}

static void stateSchedule() {
  linkUp();
  stateBuilds = 0;
  broker.published.clear();
  passes(59, 1000);
  expect(!stateBuilds, "unwatched: nothing built within 60 s");
  passes(2, 1000);
  expect(stateBuilds == 1 && count(UP() + "state") == 1, "and then once, sent after 60 s");
  down("watch", "{\"watch\":60}");
  pass();
  stateBuilds = 0;
  broker.published.clear();
  passes(100, 100);
  expect(stateBuilds >= 4 && stateBuilds <= 6 && broker.published.empty(), "watched: at most every 2 s, unchanged");
  stateText = "{\"mode\":\"heat\"}";
  passes(25, 100);
  expect(published(UP() + "state {\"mode\":\"heat\"}"), "a change goes out");
  passes(120, 1000);
  stateBuilds = 0;
  passes(30, 1000);
  expect(stateBuilds <= 1, "the watch ends");
}

// The largest free block holds a state document and not the capabilities: "caps" waits, state still goes out.
static void capsWithoutRoom() {
  linkUp();
  broker.published.clear();
  ESP.maxBlock = 3000;
  down("hello", "{}");
  passes(5);
  expect(count(UP() + "caps") == 0 && count(UP() + "state") == 1, "no room for caps: state is sent all the same");
  ESP.maxBlock = 30000;
  pass();
  expect(count(UP() + "caps") == 1, "and caps once there is room");
}

static void pauseAndResume() {
  boot();
  quiet();
  const size_t none = liveBytes;
  link(publicLine());
  wire.answer = http(DONE);
  passes(10);
  quiet();
  expect(status() == "connected" && liveBytes > none, "a block is held while the link is up");
  const int aborts = wire.aborts;
  cloudPause();
  quiet();
  expect(liveBytes == none && wire.aborts > aborts, "nothing is held after a pause, the connection is dropped");
  const int connects = broker.connects, opens = wire.opens;
  jobRuns = true;
  passes(100, 1000);
  expect(liveBytes == none, "and nothing is held during the job");
  expect(status() == "paused for an update" && wire.opens == opens, "no attempt during a job");
  allFields();
  jobRuns = false;
  pass(1);
  pass(1999);
  expect(wire.opens == opens, "not before 2 s");
  pass(2);
  expect(broker.connects == connects + 1, "back 2 s later");
  flashing = true;
  pass();
  quiet();
  expect(liveBytes == none, "a flash write drops it too");
  flashing = false;
  passes(5, 1000);
  expect(status() == "connected", "and back after a refused job");

  boot();
  link(publicLine());
  wire.answer = http(WAITING);
  const size_t before = liveBytes;
  peakBytes = liveBytes;
  pass();
  expect(peakBytes - before <= tlsbudget::CLOUD_HELD_DRAM, "an attempt to link stays within CLOUD_HELD_DRAM");
}

static void backoff() {
  linkUp();
  wire.reachable = false;
  broker.alive = false;
  pass();
  expect(wire.closes >= 1, "the connection ended");
  for (uint32_t s : {5, 10, 20, 40, 80, 160, 320, 640, 900}) {
    expect(attemptAfter(s * 1000 - 500, s * 1000 + 15500), "5, 10, 20 ... 900 s and up to 15 s more");
    if (s == 5)
      expect(status() == "cannot reach cloud.example.invalid port 8883: the network here may block it",
             "the server that cannot be reached");
  }
  expect(attemptAfter(3599000, 3616000), "an hour after 10 failures");
  wire.reachable = true;
  expect(attemptAfter(3599000, 3616000), "the next attempt connects");
  passes(70, 1000);
  broker.alive = false;
  wire.reachable = false;
  pass();
  expect(attemptAfter(4500, 20500), "a connection of 60 s starts the backoff anew");
}

static void refusalsAndRemoval() {
  linkUp();
  broker.alive = false;
  broker.answer = MQTT_CONNECT_UNAUTHORIZED;
  pass();
  for (int i = 0; i < 3; i++) attemptAfter(0, 60000);
  expect(!(record().flags & CLOUD_F_LINKED) && field("account") == "" &&
             status() == "the server no longer accepts this dongle: paste a new line from Add a dongle" &&
             (record().flags & CLOUD_F_SECRET),
         "three refusals: the account is cleared");
  broker.answer = 0;
  expect(attemptAfter(0, 100000), "and it keeps trying");
  passes(5);
  expect(status() == "connected", "a restored server gets it back");

  down("link", "{\"account\":\"\"}");
  pass();
  const int opens = wire.opens;
  passes(100, 60000);
  expect(status() == "removed from the account" && wire.opens == opens && !(record().flags & CLOUD_F_SECRET),
         "an empty account: removed, no attempt until a new line");
  expect(link(publicLine()) == 200, "a new line");
  pass();
  expect(wire.opens == opens + 1, "makes an attempt again");
}

static void conditions() {
  struct Case {
    const char *what, *status;
    void (*set)();
  };
  const Case cases[] = {
      {"no station", "no network", [] { WiFi.connected = false; }},
      {"a bridge client", "waiting: TCP bridge client connected", [] { bridge = true; }},
      {"a command is pending", "waiting: a command for the unit is pending", [] { unitBusy = true; }},
      {"no memory", "not enough free memory", [] { wire.noRoom = "not enough free memory"; }},
  };
  for (const Case &c : cases) {
    boot();
    link(publicLine());
    c.set();
    passes(100, 1000);
    expect(!wire.opens, c.what);
    expect(status() == c.status, c.status);
  }
  boot();
  link(publicLine());
  crashes = 1;
  cloudBegin();
  wire.answer = http(DONE);
  passes(5, 1000);
  expect(!wire.opens && status() == "waiting after a restart from a fault", "a boot after a crash");
  fake_ms += 10 * 60 * 1000;
  passes(3, 1000);
  expect(wire.opens, "after 10 minutes");

  linkUp();
  ESP.freeNow = tlsbudget::SPARE - 1;
  pass();
  expect(field("connected") == "false" && status() == "not enough free memory", "a held link gives way");

  boot();
  link(publicLine());
  tls.mfln = false;
  wire.answer = http(WAITING);
  pass();
  expect(status() == "the server ignores the fragment length" && tls.sent.empty(), "a server without MFLN");
}

static void networkName() {
  linkUp();
  expect(configSave() && (pass(), status() == "connected"), "a save that keeps the name keeps the link");
  memset(cfg.wifi_ssid, 0, sizeof(cfg.wifi_ssid));
  strcpy(cfg.wifi_ssid, "cafe");
  configSave();
  pass();
  expect(status() == "the Wi-Fi network changed: paste a new line from Add a dongle" && field("net_changed") == "true" &&
             field("linked") == "false" && field("key") == "false" && field("connected") == "false",
         "another name ends the link");
  allFields();
  const int opens = wire.opens;
  passes(100, 60000);
  expect(wire.opens == opens, "and nothing is sent");
  link(publicLine());
  expect(field("net_changed") == "false" && !strcmp(record().ssid, "cafe"), "a new line clears it and stores the name");

  // A waiting line ends with the network name too.
  memset(cfg.wifi_ssid, 0, sizeof(cfg.wifi_ssid));
  strcpy(cfg.wifi_ssid, "third");
  configSave();
  pass();
  expect(field("linking") == "false" && !(record().flags & CLOUD_F_TOKEN), "no token survives it");

  // Without a save since the boot: the gate before the connect.
  linkUp();
  cloudPause();
  strcpy(cfg.wifi_ssid, "elsewhere");
  const int before = wire.opens;
  passes(10, 1000);
  expect(wire.opens == before && field("net_changed") == "true", "checked before every connect");
}

static void pendingSecrets() {
  // A linked dongle, a line the server never answers but with "waiting": given up after 30 minutes.
  linkUp();
  const std::string old = hex(record().secret);
  link(publicLine());
  expect(old != hex(record().pending), "a new secret");
  wire.answer = http(WAITING);
  passes(3);
  broker.answer = MQTT_CONNECT_BAD_CREDENTIALS;
  fake_ms += 30 * 60 * 1000;
  passes(1, 10);
  passes(1, 2001);
  expect(field("linking") == "false" && field("last_error") == "The line ran out: press Add a dongle again." &&
             broker.pass != old,
         "the line runs out; one login tries the pending secret");
  expect(!(record().flags & (CLOUD_F_PENDING | CLOUD_F_TOKEN)) && (record().flags & CLOUD_F_LINKED),
         "refused: it is dropped");
  broker.answer = 0;
  passes(5, 1000);
  expect(broker.pass == old && status() == "connected", "and the old link is back");

  // The server took it and the answer was lost.
  boot();
  link(publicLine());
  const std::string pending = hex(record().pending);
  wire.answer = "";
  passes(2);
  expect(act("cancel") == 200 && field("linking") == "false" && !(record().flags & CLOUD_F_TOKEN), "cancel");
  passes(1, 2001);
  expect(broker.pass == pending && (record().flags & CLOUD_F_SECRET) && !(record().flags & CLOUD_F_PENDING),
         "accepted: promoted");

  // No connection: kept, tried again with the backoff.
  boot();
  link(publicLine());
  passes(2);
  act("cancel");
  wire.reachable = false;
  passes(1, 2001);
  expect(record().flags & CLOUD_F_PENDING, "no connection: it stays pending");
  wire.reachable = true;
  expect(attemptAfter(4500, 20500) && (record().flags & CLOUD_F_SECRET), "and is tried again");

  // A cancelled line of another server leaves nothing behind.
  linkUp();
  link(ownLine());
  act("cancel");
  passes(1, 2001);
  expect(wire.name == "cloud.example.invalid" && !(record().flags & (CLOUD_F_NEXT | CLOUD_F_TOKEN)) &&
             status() == "connected",
         "cancel: the old link is back");
}

// No copy holds the secret the dongle linked with: every secret here is random, so what is left is compared.
static bool secretsGone() {
  for (uint32_t base : {0x3F9000u, 0x3FA000u})
    for (size_t field : {offsetof(CloudRecord, secret), offsetof(CloudRecord, pending)}) {
      const uint8_t *b = at(base + field);
      for (int i = 1; i < 32; i++)
        if (b[i] != b[0] || (b[0] != 0 && b[0] != 0xFF)) return false;
    }
  return true;
}

static void forgetAndStop() {
  linkUp();
  link(publicLine());
  expect(act("forget") == 200 && field("on") == "false" && field("key") == "false" && field("linking") == "false" &&
             status() == "off",
         "forget");

  linkUp();
  broker.published.clear();
  act("forget");
  expect(published(UP() + "unlink {}"), "forget tells the server");

  linkUp();
  link(ownLine());
  wire.answer = http(DONE);
  passes(10);
  expect(act("forget") == 200 && field("source") == "own" && field("key") == "false", "forget keeps the server");

  linkUp();
  link(publicLine());
  expect(act("off") == 200 && field("linking") == "false" && !(record().flags & CLOUD_F_TOKEN), "off ends a waiting line");

  // A save that fails (the first, then the second): the copies are erased and the record written again.
  for (bool second : {false, true}) {
    linkUp();
    link(ownLine());
    wire.answer = http(DONE);
    passes(10);
    const std::string id = idName();
    const uint32_t first = inForce() == 0x3F9 ? 0x3FA : 0x3F9;
    fakeFlash.eraseFailSector = second ? inForce() : first;
    fakeFlash.eraseFailOnce = true;
    expect(act("forget") == 200 && fakeFlash.eraseFailSector == -1, "forget with one failed write");
    fakeFlash.eraseFailOnce = false;
    expect(field("key") == "false" && field("source") == "own" && idName() == id && !id.empty() && secretsGone(),
           "no secret in either copy, server and name kept");
  }
  // A sector that cannot be erased: refused, and no secret is in force.
  linkUp();
  fakeFlash.eraseFailSector = inForce();
  expect(act("forget") == 409, "a sector that cannot be erased");
  fakeFlash.eraseFailSector = -1;
  CloudRecord left = record();
  expect(!(left.flags & (CLOUD_F_SECRET | CLOUD_F_PENDING)), "the secrets are not in force");

  linkUp();
  cloudStop();
  const int writes = fakeFlash.writes;
  down("link", "{\"account\":\"late\"}");
  passes(5, 1000);
  expect(fakeFlash.writes == writes && act("link", publicLine().c_str()) == 409, "nothing after a factory reset began");
  cloudBegin();
}

// ------------------------------------------------------------------ the random login name
// A record as 2.5.0-rc6 left it (no login name block), linked on the public server, the link on; then the boot.
static void earlier(uint8_t flags) {
  boot();
  CloudRecord r = record();
  r.flags = flags;
  if (flags & CLOUD_F_SECRET) memset(r.secret, 0x11, sizeof(r.secret));
  if (flags & CLOUD_F_PENDING) memset(r.pending, 0x22, sizeof(r.pending));
  strcpy(r.account, "owner");
  memcpy(r.ssid, cfg.wifi_ssid, sizeof(r.ssid));
  CloudIdent none = {};
  expect(cloudPrefsSave(r, nullptr, &none) && cloudPrefsSave(r, nullptr, &none) && cloudBitsSet(true, true),
         "the record of before");
  cloudBegin();
}

static void drop_() {
  broker.alive = false;
  pass();
}

static void randomName() {
  // After the update a linked dongle logs in as before and writes nothing.
  earlier(CLOUD_F_SECRET | CLOUD_F_LINKED);
  const int writes = fakeFlash.writes, erases = fakeFlash.erases;
  passes(5);
  expect(status() == "connected" && broker.user == MAC_NAME && idName().empty() && fakeFlash.writes == writes &&
             fakeFlash.erases == erases,
         "an rc6 link: the MAC name, no write");

  // Its next line: enrolment and the pending secret under the id, the old secret still under the MAC name.
  link(publicLine());
  const std::string id = idName();
  wire.answer = http(WAITING);
  pass();
  expect(id.size() == 32 && id != MAC_NAME && tls.sent.find(id) != std::string::npos &&
             tls.sent.find(MAC_NAME) == std::string::npos,
         "the line enrols under 32 random characters");
  broker.answer = MQTT_CONNECT_BAD_CREDENTIALS;
  act("cancel");
  passes(1, 2001);
  expect(broker.user == id && !(record().flags & CLOUD_F_PENDING), "the pending secret: the id");
  broker.answer = 0;
  passes(5, 1000);
  expect(broker.user == MAC_NAME && status() == "connected", "the old secret: the MAC name");

  // A second line keeps the id; "done" and from then on the id.
  link(publicLine());
  expect(idName() == id, "the id is kept");
  wire.answer = http(DONE);
  passes(10);
  expect(status() == "connected" && broker.user == id && broker.willTopic == "msb/d/" + id + "/up/online" &&
             broker.filter == "msb/d/" + id + "/down/#",
         "linked under the id");

  // A move to another server: its new secret is made, enrolled and used under the id.
  link(ownLine());
  wire.answer = http(DONE);
  passes(10);
  expect(status() == "connected" && wire.name == "own.example.invalid" && broker.user == id, "moved, the same id");

  // A pending secret of rc6, then a line of another server that is refused: that secret stays with the MAC name.
  earlier(CLOUD_F_SECRET | CLOUD_F_PENDING | CLOUD_F_LINKED);
  link(ownLine());
  const std::string pending = hex(record().pending);
  wire.answer = refusal("used");
  passes(2);
  expect(broker.user == MAC_NAME && broker.pass == pending && !idName().empty(), "made before the id: the MAC name");

  // Forget, another network, removal and a refused pending secret keep the id.
  linkUp();
  const std::string kept = idName();
  expect(broker.user == kept && act("forget") == 200 && idName() == kept, "forget keeps it");
  expect(link(publicLine()) == 200 && idName() == kept, "the next line uses it");
  wire.answer = http(DONE);
  passes(10);
  down("link", "{\"account\":\"\"}");
  pass();
  expect(status() == "removed from the account" && idName() == kept, "removal keeps it");
  link(publicLine());
  wire.answer = refusal("used");
  broker.answer = MQTT_CONNECT_BAD_CREDENTIALS;
  passes(3);
  expect(!(record().flags & CLOUD_F_PENDING) && idName() == kept, "a refused pending secret keeps it");
  broker.answer = 0;
  linkUp();
  const std::string before = idName();
  cloudPause();
  strcpy(cfg.wifi_ssid, "cafe");
  passes(10, 1000);
  expect(field("net_changed") == "true" && idName() == before, "another network keeps it");
  link(publicLine());
  expect(idName() == before, "and the new line uses it");

  // Two dongles, and a dongle after a factory reset, have different ids.
  linkUp();
  const std::string one = idName();
  linkUp();
  expect(idName() != one && !one.empty(), "another id");

  // Earlier firmware saves once after a downgrade: the id is still found and the link comes up under it.
  linkUp();
  const std::string down_ = idName();
  CloudRecord r = record();
  CloudIdent none = {};
  cloudPrefsSave(r, nullptr, &none);
  drop_();
  passes(30, 1000);
  expect(broker.user == down_ && status() == "connected", "the other copy's block");
}

int main() {
  offAndLink();
  randomName();
  linking();
  refusedLines();
  sameLineAgain();
  failedWrites();
  badLines();
  otherServer();
  messages();
  retainedOnline();
  retainedWillForbidden();
  pendingSecretPlainConnect();
  pendingSecretSecondHandshakeFails();
  noClientBuffer();
  stateSchedule();
  capsWithoutRoom();
  pauseAndResume();
  backoff();
  refusalsAndRemoval();
  conditions();
  networkName();
  pendingSecrets();
  forgetAndStop();
  printf("cloud link: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
