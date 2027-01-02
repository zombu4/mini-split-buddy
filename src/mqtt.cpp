// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// mqtt.cpp - MQTT state publishing, command topics, Home Assistant discovery.
#include "mqtt.h"
#include "online.h"
#include "onlineprefs.h"
#include "acaux.h"
#include "apiv1.h"
#include "config.h"
#include "diag.h"
#include "web.h"
#include "proto/registry.h"
#include "settings.h"
#include "hal/net.h"
#include "hal/sys.h"
#include "hal/wifi.h"
#include <PubSubClient.h>
#include <memory>

static hal::net::TcpClient net;
static PubSubClient mq(net);
static bool enabled = false;
static uint32_t lastTry = 0, lastPub = 0, lastLook = 0;
static bool pubSoon = false;
static uint32_t lastStateMs = 0;
static String lastClimate;    // neutral state of the last publish
static String lastDiscovery;  // what the last discovery was built from; "" = publish it
static size_t discNext = 0;   // number of the next discovery message to publish
static bool discPending = false;  // the discovery under way has messages left
static uint32_t lastBigMs = 0;    // time of the AUX big status at the last publish
static String refusal;        // a refused command still to be reported on <prefix>/error
static DiscoveryRepublish republish;
static bool missed = false;   // a message came during an online job and was not read
static bool availDue = false; // "online" of a new connection is still to be published
static uint32_t passStart = 0;  // when the running pass of mqttLoop() began
// The birth topic openHAB's Home Assistant binding publishes to, and Home Assistant's default
// (https://www.home-assistant.io/integrations/mqtt/, "Birth and last will").
static const char HA_STATUS[] = "homeassistant/status";  // also matched by apiBirthMessage()

static const size_t DISCOVERY_PER_PASS = 4;  // each may wait on the socket

// A broker that is slow but alive makes each publish wait on the socket, and while loop() is held the cloud link sends
// nothing: its server drops it after 15 s of that in the worst case (keep-alive 30 s, cloud.cpp). Once a pass has
// taken this long it publishes nothing more, and what is left goes out on a later pass.
static const uint32_t PASS_MS = 5000;

static const uint32_t LOOK_MS = 500;  // how often the state and the module are compared with what was published

// The longest refusal text published. It names the command key, which a topic can make longer than the client's
// buffer (1536 bytes, mqttBegin) takes; publish() then fails (PubSubClient.cpp:450-452) and the connection is dropped.
static const size_t REFUSAL_MAX = 200;

static String topic(const char *suffix) { return String(settingsMqttBase(cfg)) + "/" + suffix; }

// The availability topic of the running connection: after a change of the base topic the old one is set offline.
static String availTopic;

// A retained message written straight to the socket, so its size is not bound by the client's buffer (the state
// document is larger than that). A header or payload that did not go out whole leaves the broker waiting for the
// rest, and whatever came next would be read as that rest: the connection is dropped and mqttLoop() makes a new one.
static void publishRetained(const char *t, const char *payload, size_t len) {
  if (!mq.connected()) return;
  bool ok = mq.beginPublish(t, len, true);  // false on a short header write (PubSubClient.cpp:525-538)
  if (ok && len) ok = mq.write(reinterpret_cast<const uint8_t *>(payload), len) == len;
  if (ok) mq.endPublish();
  else net.stop();
  diagFeed();  // each publish may wait on the socket; tell the stall watchdog this pass is progressing
}

// The same for a short message that goes through the client's buffer (availability, error).
static void publishShort(const char *t, const char *payload, bool retained) {
  if (mq.connected() && !mq.publish(t, payload, retained)) net.stop();
}

static bool passSpent() { return millis() - passStart >= PASS_MS; }

// <discovery prefix>/status, where the prefix is not "homeassistant".
static String prefixStatus() { return String(settingsDiscoveryPrefix(cfg)) + "/status"; }

static void onMessage(char *t, uint8_t *payload, unsigned int len) {
  // While an online job runs nothing is put together here: the strings and the command would be allocated with
  // operator new, which restarts the dongle when it fails. mqttLoop() reports the message once the job has ended.
  if (onlineBusy()) {
    missed = true;
    return;
  }
  String tp(t);
  const int birth = apiBirthMessage(t, prefixStatus().c_str(), payload, len);
  if (birth >= 0) {
    // Only a flag: nothing is published from here, the client has one buffer for both directions.
    if (cfg.mqtt_discovery && birth)
      republish.online(millis(), static_cast<uint32_t>(random(0x7FFFFFFF)), discPending);
    return;
  }
  String base = topic("set/");
  if (!tp.startsWith(base)) return;
  String key = tp.substring(base.length());
  String val;
  val.reserve(len);
  for (unsigned int i = 0; i < len; i++) val += (char)payload[i];
  String err;
  std::vector<JsonField> fields{JsonField{key.c_str(), J_TEXT, val.c_str()}};
  // clean_schedule is a setting of the dongle, not a command for the unit: it goes through the settings rules and is
  // stored. Anything else is a command. A refused one changes nothing: it is reported, and the state goes out again
  // as it is.
  if (key == "clean_schedule") {
    fields[0].key = "clean_enabled";
    std::unique_ptr<Config> n(new Config(cfg));
    const SettingsResult r = settingsApply(cfg, *n, fields, false, LiveNet());
    if (r.error.length()) refusal = key + ": " + r.error.c_str();
    else if (n->clean_enabled != cfg.clean_enabled) {
      if (configWrite(*n)) cfg = *n;
      else refusal = key + ": flash write failed";
    }
  } else if (apiKeyCommand(fields, err) != 200) {
    refusal = key + ": " + err;
  }
  pubSoon = true;
}

// sent counts the messages of this pass that went to publishRetained(). Once the pass is spent it stays spent, so they
// are the first of those asked for.
static void emitDiscovery(void *sent, const std::string &t, const std::string &payload) {
  if (passSpent()) return;
  publishRetained(t.c_str(), payload.c_str(), payload.size());
  ++*static_cast<size_t *>(sent);
}

// Discovery describes the active module; it is published again when the module, its capabilities, its set point
// limits or its extras change. Without a module, and until the module has a status (its extras are "{}" until
// then), nothing is sent and the retained documents stay as they are. The messages go out a few per pass, in the
// order apiDiscovery numbers them. look: compare with what was published, so that a change starts over.
static void discoveryLoop(bool look) {
  if (republish.due(millis())) {
    lastDiscovery = String();  // everything is published again from message 0
    look = true;
  }
  if (!look && !discPending) return;
  const AcProtocol *p = apiProtocol();
  if (!p) return;
  DiscoveryInfo d;
  d.protocol = p->name();
  d.caps = p->caps();
  apiTargetSpan(*p, d.targetMin, d.targetMax);
  String x;
  p->extrasJson(x);
  d.extras = apiExtras(x.c_str());
  if (d.extras.empty()) return;  // no status yet
  if (!p->discoveryReady()) return;  // what the unit has is not all known yet
  UnitCodes codes;
  d.unitCodes = p->unitCodes(codes);
  for (const JsonField &f : d.extras) {
    if (p->extraReadOnly(f.key.c_str())) d.readOnly.push_back(f.key);
    ExtraInfo info;
    if (p->extraInfo(f.key.c_str(), info)) d.info.emplace_back(f.key, info);
  }
  const String sig = apiDiscoverySignature(d).c_str();
  if (sig != lastDiscovery) {
    lastDiscovery = sig;
    discNext = 0;
    discPending = true;
  }
  if (!discPending) return;
  String id = String(settingsMqttBase(cfg));
  id.replace('/', '_');
  d.id = id.c_str();
  d.name = cfg.hostname;
  d.firmware = FW_VERSION;
  d.base = settingsMqttBase(cfg);
  d.discPrefix = settingsDiscoveryPrefix(cfg);
  d.auxSensors = p->id() == PROTO_AUX;
  size_t sent = 0;
  const size_t total = apiDiscovery(d, emitDiscovery, &sent, discNext, DISCOVERY_PER_PASS);
  discNext += sent;
  discPending = discNext < total;
}

void mqttBegin() {
  mqttStop();
  enabled = cfg.mqtt_enabled && cfg.mqtt_host[0];
  if (!enabled) return;
  mq.setServer(cfg.mqtt_host, cfg.mqtt_port);
  mq.setBufferSize(1536);
  mq.setCallback(onMessage);
  mq.setSocketTimeout(2);   // broker reply wait (PubSubClient default 15 s blocks loop())
  net.setTimeout(2000);
  // With the cloud link on, one of its connection attempts may hold loop() for up to 34 s: the longer keep-alive lets
  // this connection live through it. Switching the link on or off calls this again, which connects anew.
  bool cloudOn = false, belongs = false;
  cloudBitsGet(cloudOn, belongs);
  mq.setKeepAlive(cloudOn ? 60 : 15);
  lastTry = 0;
}

void mqttStop() {
  if (mq.connected()) {
    mq.publish(availTopic.c_str(), "offline", true);
    mq.disconnect();
  }
  enabled = false;
  missed = false;
}

void mqttRelease() {
  mqttStop();  // publishes "offline" while the buffer is whole
  mq.setBufferSize(8);
  lastClimate = String();
  lastDiscovery = String();
  availTopic = String();
  refusal = String();
}

void mqttPublishStateSoon() { pubSoon = true; }
bool mqttConnected() { return enabled && mq.connected(); }

void mqttLoop() {
  if (!enabled || !hal::wifi::connected()) return;
  uint32_t now = passStart = millis();
  if (!mq.connected()) {
    if (onlineBusy()) return;  // no connect and no topic strings during a job
    if (lastTry && now - lastTry < 60000) return;
    lastTry = now;
    String avail = topic("availability");
    availTopic = avail;
    const char *user = cfg.mqtt_user[0] ? cfg.mqtt_user : nullptr;
    const char *pass = cfg.mqtt_user[0] ? cfg.mqtt_pass : nullptr;
    String cid = String(cfg.hostname) + "-" + String(hal::sys::chipId(), HEX);
    bool ok = mq.connect(cid.c_str(), user, pass, avail.c_str(), 0, true, "offline");
    diagFeed();
    if (!ok) return;
    availDue = true;
    mq.subscribe(topic("set/#").c_str());
    if (cfg.mqtt_discovery) {
      mq.subscribe(HA_STATUS);
      if (prefixStatus() != HA_STATUS) mq.subscribe(prefixStatus().c_str());
    }
    republish.clear();  // a new connection publishes discovery anyway
    lastDiscovery = String();
    discPending = false;
    pubSoon = true;
  }
  mq.loop();  // the keep-alive: the connection stays
  if (availDue && !passSpent()) {
    publishShort(availTopic.c_str(), "online", true);
    availDue = false;
  }
  if (onlineBusy()) return;  // state, discovery and refusals wait until the job has ended
  if (missed) {
    // It may have been a command or Home Assistant's "online": say so, and publish everything again.
    missed = false;
    refusal = "busy with an update or a check";
    lastDiscovery = String();
    pubSoon = true;
  }
  if (refusal.length() && !passSpent()) {
    publishShort(topic("error").c_str(), apiClip(refusal.c_str(), REFUSAL_MAX).c_str(), false);
    refusal = String();
  }
  const bool look = pubSoon || now - lastLook >= LOOK_MS;
  if (cfg.mqtt_discovery) discoveryLoop(look);
  if (!look || !mq.connected() || passSpent()) return;
  lastLook = now;
  const AcProtocol *p = apiProtocol();
  uint32_t stateMs = p ? p->state().ms : 0;
  // The AUX big status (coil and compressor temperatures, inverter power) arrives after the small one, whose time
  // state().ms is.
  uint32_t bigMs = p && p->id() == PROTO_AUX ? auxState().big_ms : 0;
  String climate = climateJson();
  if (pubSoon || stateMs != lastStateMs || bigMs != lastBigMs || climate != lastClimate || now - lastPub > 60000) {
    lastStateMs = stateMs;
    lastBigMs = bigMs;
    lastClimate = climate;
    String j = stateJson();
    publishRetained(topic("state").c_str(), j.c_str(), j.length());
    lastPub = now;
    pubSoon = false;
  }
}
