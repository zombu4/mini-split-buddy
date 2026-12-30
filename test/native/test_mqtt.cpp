// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of what src/mqtt.cpp does while an online job runs: onMessage() and mqttLoop() are cut out by run.sh,
// the client records what reaches it. Build and run: sh test/native/run.sh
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
  bool connect(const char *, const char *, const char *, const char *, int, bool, const char *) {
    connects++;
    up = true;
    return true;
  }
  void subscribe(const char *) {}
} mq;

namespace hal::wifi { static bool connected() { return true; } }
namespace hal::sys { static uint32_t chipId() { return 1; } }
static void diagFeed() {}

static bool busy = false;
static bool onlineBusy() { return busy; }
static const AcProtocol *apiProtocol() { return nullptr; }  // no module runs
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
static void publishShort(const char *t, const char *payload, bool) { published.push_back(std::string(t) + " " + payload); }
static void publishRetained(const char *t, const char *payload, size_t) {
  published.push_back(std::string(t) + " " + payload);
}
static void discoveryLoop(bool) {}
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

  printf("mqtt during an online job: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
