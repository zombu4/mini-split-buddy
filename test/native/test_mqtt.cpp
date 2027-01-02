// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of what src/mqtt.cpp does while an online job runs, and of the keep-alive it takes with the cloud
// link on, and of how long one pass publishes to a slow broker: onMessage(), mqttBegin(), mqttLoop(), emitDiscovery()
// and discoveryLoop() are cut out by run.sh, the client records what reaches it. Build and run: sh test/native/run.sh
#include <Arduino.h>
#include <memory>
#include <string>
#include <vector>
#include "api_core.h"
#include "config.h"
#include "settings.h"

uint32_t fake_ms = 100000;
EspStub ESP;
Config cfg;

static int fails = 0, checks = 0;
static void expect(bool ok, const char *what) { checks++; if (!ok) { fails++; printf("FAIL: %s\n", what); } }

static const unsigned char HEX = 16;
static long random(long) { return 1; }
struct Client {
  bool up = true;
  int loops = 0, connects = 0;
  bool connected() const { return up; }
  void loop() { loops++; }
  uint32_t connectMs = 0;  // what a connect takes
  bool connect(const char *, const char *, const char *, const char *, int, bool, const char *) {
    fake_ms += connectMs;
    connects++;
    up = true;
    return true;
  }
  void subscribe(const char *) {}
  // What mqttBegin() sets.
  uint16_t keepAlive = 15;
  void setServer(const char *, uint16_t) {}
  void setBufferSize(uint16_t) {}
  void setCallback(void (*)(char *, uint8_t *, unsigned int)) {}
  void setSocketTimeout(uint16_t) {}
  void setKeepAlive(uint16_t seconds) { keepAlive = seconds; }
} mq;
static struct {
  void setTimeout(int) {}
} net;
static int stops = 0;
static void mqttStop() {
  stops++;
  mq.up = false;
}
static bool cloudOn = false;
static bool cloudBitsGet(bool &on, bool &belongs) {
  on = cloudOn;
  belongs = false;
  return true;
}
void mqttBegin();

namespace hal::wifi { static bool connected() { return true; } }
namespace hal::sys { static uint32_t chipId() { return 1; } }
static void diagFeed() {}

static bool busy = false;
static bool onlineBusy() { return busy; }
// A module with one extra, so that there is something to discover; none runs while unit is null.
struct Unit : AcProtocol {
  ClimateState st{};
  ProtoId id() const override { return PROTO_AUX; }
  const char *name() const override { return "aux"; }
  LineSettings line() const override { return LineSettings{}; }
  void begin() override {}
  void end() override {}
  void loop() override {}
  bool linkUp() const override { return true; }
  bool busy() const override { return false; }
  void numbered(uint16_t) override {}
  uint16_t unfinished() const override { return 0; }
  KeyMask failedKeys() const override { return 0; }
  const ClimateState &state() const override { return st; }
  uint32_t caps() const override { return 0; }
  void targetRange(ClMode, float &lo, float &hi) const override { lo = 16; hi = 32; }
  bool apply(const ClimateCommand &, String &) override { return true; }
  void extrasJson(String &out) const override { out = String("{\"display\":true}"); }
  bool applyExtra(const String &, const String &, String &) override { return true; }
  size_t probe(uint8_t *, size_t) const override { return 0; }
  bool frameSeen() const override { return true; }
  void setListenOnly(bool) override {}
  void setPaused(bool) override {}
  uint32_t trafficCount() const override { return 0; }
};
static Unit *unit = nullptr;
static const AcProtocol *apiProtocol() { return unit; }
const char *settingsDiscoveryPrefix(const Config &) { return "homeassistant"; }
static struct { uint32_t big_ms; } aux = {0};
static decltype(aux) &auxState() { return aux; }
static int climates = 0;
static String climateJson() { climates++; return String("{}"); }
static String stateJson() { return String("{\"state\":1}"); }
static int commands = 0;
static int apiKeyCommand(const std::vector<JsonField> &, String &) { commands++; return 200; }
const char *settingsMqttBase(const Config &) { return "dongle"; }
SettingsResult settingsApply(const Config &, Config &, const std::vector<JsonField> &, bool, const LiveNet &) {
  commands++;
  return SettingsResult();
}
bool configWrite(Config &) { return true; }

// mqtt.cpp's own state and helpers, as it declares them.
static bool enabled = true;
static uint32_t lastTry = 0, lastPub = 0, lastLook = 0;
static bool pubSoon = false;
static uint32_t lastStateMs = 0;
static String lastClimate, lastDiscovery;
static bool discPending = false;
static uint32_t lastBigMs = 0;
static String refusal, availTopic;
static DiscoveryRepublish republish;
static bool missed = false;
static const char HA_STATUS[] = "homeassistant/status";
static const uint32_t LOOK_MS = 500;
static const size_t REFUSAL_MAX = 200;
static String topic(const char *suffix) { return String("dongle/") + suffix; }
static String prefixStatus() { return String("homeassistant/status"); }
static std::vector<std::string> published;  // "topic payload"
static uint32_t publishMs = 0;              // what a publish to a slow broker takes
static void publishShort(const char *t, const char *payload, bool) {
  fake_ms += publishMs;
  published.push_back(std::string(t) + " " + payload);
}
static void publishRetained(const char *t, const char *payload, size_t) {
  fake_ms += publishMs;
  published.push_back(std::string(t) + " " + payload);
}
static size_t discNext = 0;
static bool availDue = false;
static uint32_t passStart = 0;
void mqttLoop();

#include "msb_mqtt.inc"

static void message(const char *topicName, const char *text) {
  char t[64];
  snprintf(t, sizeof(t), "%s", topicName);
  std::vector<uint8_t> p(text, text + strlen(text));
  onMessage(t, p.data(), static_cast<unsigned>(p.size()));
}
static bool sent(const char *what) {
  for (const std::string &p : published)
    if (p == what) return true;
  return false;
}
static void pass() {
  fake_ms += 1000;
  mqttLoop();
}

int main() {
  cfg.mqtt_discovery = 1;
  strcpy(cfg.hostname, "dongle");
  message("dongle/set/mode", "cool");
  expect(commands == 1, "a command is applied");
  pass();
  expect(sent("dongle/state {\"state\":1}"), "the state goes out");

  // A job: the keep-alive goes on; nothing is read, built or published.
  busy = true;
  published.clear();
  refusal = "swing: refused before the job";
  pubSoon = true;
  lastDiscovery = "published";
  const int loopsBefore = mq.loops, climatesBefore = climates;
  message("dongle/set/mode", "heat");
  message("homeassistant/status", "online");
  for (int i = 0; i < 100; i++) pass();
  expect(mq.loops == loopsBefore + 100, "busy: the client's loop runs");
  expect(published.empty() && climates == climatesBefore && commands == 1, "busy: nothing built, applied or published");
  expect(refusal == "swing: refused before the job" && lastDiscovery == "published", "busy: all of it waits");

  busy = false;
  pass();
  expect(sent("dongle/error busy with an update or a check"), "after: the message that was not read is reported");
  expect(sent("dongle/state {\"state\":1}") && lastDiscovery == "", "after: state and discovery anew");
  published.clear();
  refusal = "swing: refused before the job";
  pass();
  expect(sent("dongle/error swing: refused before the job"), "a waiting refusal goes out");
  published.clear();
  pass();
  expect(!sent("dongle/error busy with an update or a check"), "reported once");

  // Not connected during a job: no connect.
  busy = true;
  mq.up = false;
  lastTry = 0;
  for (int i = 0; i < 100; i++) pass();
  expect(mq.connects == 0 && published.empty(), "busy and not connected: no connect");
  busy = false;
  pass();
  expect(mq.connects == 1, "then it connects");

  // The keep-alive follows the cloud link's switch, and switching it reconnects once.
  cfg.mqtt_enabled = 1;
  strcpy(cfg.mqtt_host, "broker");
  for (bool on : {true, false}) {
    cloudOn = on;
    const int connects = mq.connects, before = stops;
    mqttBegin();
    for (int i = 0; i < 100; i++) pass();
    expect(mq.keepAlive == (on ? 60 : 15), on ? "60 s with the cloud link on" : "15 s with it off");
    expect(mq.connects == connects + 1 && stops == before + 1, "one reconnect");
  }

  // A slow broker: a pass publishes nothing more once it has taken PASS_MS, and the rest follows, each message once.
  Unit module;
  unit = &module;
  cfg.mqtt_discovery = 1;
  mq.up = true;
  enabled = true;
  published.clear();
  lastDiscovery = String();
  pubSoon = true;
  for (int i = 0; i < 100; i++) pass();
  std::vector<std::string> quick;  // the discovery messages a quick broker gets
  for (const std::string &p : published)
    if (p.rfind("homeassistant/", 0) == 0) quick.push_back(p);
  expect(quick.size() > DISCOVERY_PER_PASS && !discPending, "discovery goes out");

  published.clear();
  lastDiscovery = String();
  pubSoon = true;
  refusal = "swing: refused";
  publishMs = 2000;
  std::vector<std::string> slow;
  bool bounded = true;
  bool stateWaited = false;
  for (int i = 0; i < 100; i++) {
    const uint32_t before = fake_ms;
    pass();
    if (fake_ms - before - 1000 > PASS_MS + publishMs) bounded = false;
    if (i == 0) stateWaited = !sent("dongle/state {\"state\":1}") && pubSoon;
  }
  for (const std::string &p : published)
    if (p.rfind("homeassistant/", 0) == 0) slow.push_back(p);
  expect(bounded, "slow broker: a pass ends soon after PASS_MS");
  expect(slow == quick && !discPending, "slow broker: every discovery message once, in order");
  expect(stateWaited && sent("dongle/state {\"state\":1}") && !pubSoon, "slow broker: the state waits and follows");
  expect(sent("dongle/error swing: refused"), "slow broker: the refusal goes out");

  // A connect that used up the pass: "online" waits for the next one.
  publishMs = 0;
  published.clear();
  mq.up = false;
  lastTry = 0;
  mq.connectMs = PASS_MS;
  pass();
  expect(mq.up && published.empty(), "slow connect: nothing published in that pass");
  pass();
  expect(sent("dongle/availability online"), "slow connect: online on the next pass");
  published.clear();
  pass();
  expect(!sent("dongle/availability online"), "online once");

  printf("mqtt during an online job: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
