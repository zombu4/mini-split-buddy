// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// main.cpp - Mini Split Buddy firmware (ESP8266): protocol modules and detection, raw TCP bridge, web UI, MQTT, OTA.
// Update paths that are always available, in normal and in safe mode:
//   - HTTP upload at /update (web UI)
//   - ArduinoOTA on port 8266
// Both are serviced first in every loop() pass; the UART side is stopped before any flash write.
#include <Arduino.h>
#include <ArduinoOTA.h>
#include <ESP8266WiFi.h>
#include <ESP8266mDNS.h>
#include <Updater.h>
#include <time.h>
#include "acuart.h"
#include "apiv1.h"
#include "bridge.h"
#include "cleansched.h"
#include "config.h"
#include "diag.h"
#include "imagecheck.h"
#include "mqtt.h"
#include "netmgr.h"
#include "proto/proto_aux.h"
#include "proto/proto_haier.h"
#include "proto/proto_midea.h"
#include "proto/proto_tcl.h"
#include "proto/registry.h"
#include "protodetect.h"
#include "safemode.h"
#include "settings.h"
#include "web.h"

static uint32_t rebootAt = 0;
static bool flashing = false;
static int8_t ledPin = -1, buttonPin = -1;
static uint32_t buttonDownSince = 0;

void scheduleReboot(uint32_t delayMs) {
  uint32_t t = millis() + delayMs;
  if (t == 0) t = 1;
  rebootAt = t;
}

static void setupBoardPins() {
  if (ledPin >= 0) pinMode(ledPin, INPUT);
  if (buttonPin >= 0) pinMode(buttonPin, INPUT);
  // With the swapped UART a pin on GPIO1 / GPIO3 is not used (settings.h): a floating button input there could read
  // as held and erase the settings.
  ledPin = settingsBoardPin(cfg.uart_mode, cfg.led_pin);
  buttonPin = settingsBoardPin(cfg.uart_mode, cfg.button_pin);
  if (ledPin >= 0) {
    pinMode(ledPin, OUTPUT);
    digitalWrite(ledPin, cfg.led_inverted ? HIGH : LOW);
  }
  if (buttonPin >= 0) pinMode(buttonPin, buttonPin == 16 ? INPUT_PULLDOWN_16 : INPUT_PULLUP);
  buttonDownSince = 0;
}

// Run the detected protocol's module; if none has been detected, listen for one (nothing is transmitted).
// protoActivate ends the running module first, then opens the UART with the new module's line settings.
static void startProtocol() {
  detectStop();
  ProtoId id = static_cast<ProtoId>(cfg.protocol);
  if (cfg.proto_detected == 1 && protoById(id)) protoActivate(id);
  else detectStart(false);
}

bool flashWriteActive() { return flashing; }

void prepareForFlashWrite() {
  flashing = true;
  configHoldWrites(true);  // no settings write until the reboot that ends every upload
  diagPause(true);  // an upload may hold loop() in one handler for a long time
  detectStop();
  apiStop();
  mqttStop();
  bridgeStop();
  protoActivate(PROTO_NONE);  // ends the running module
  acUartEnd();
}

void applySettings(uint8_t changed) {
  // The clock's zone restarts nothing, so it also follows in safe mode.
  if (changed & SET_APPLY_TIME) setTZ(cfg.time_zone);
  if (gBootMode != BOOT_NORMAL || flashing) return;
  // A port that failed to open (a pin then taken by the LED or button) is tried again when those pins change.
  const bool uart = (changed & SET_APPLY_UART) || ((changed & SET_APPLY_PINS) && acUartError()[0]);
  if (uart) {
    detectStop();
    protoActivate(PROTO_NONE);
    acUartEnd();  // releases its pins before the LED and button claim theirs
  }
  // Also after a change of the UART alone: the wiring decides whether GPIO1 / GPIO3 are free for the LED and button.
  if ((changed & SET_APPLY_PINS) || uart) setupBoardPins();
  if (uart) startProtocol();
  if (changed & SET_APPLY_BRIDGE) bridgeBegin();  // stops the running one first
  if (changed & SET_APPLY_MQTT) mqttBegin();      // stops the running one first
}

// Activity LED: dark while idle, a short flash for traffic the running protocol module counts (frames received or
// sent, discarded line noise), for detection probes and for bytes through the raw bridge, so the LED shows the RX/TX
// traffic on the AC line.
static const uint32_t LED_FLASH_MS = 60;

static void ledLoop() {
  if (ledPin < 0) return;
  static uint32_t lastSum = 0, flashStart = 0;
  static bool lit = false;
  const AcProtocol *p = protoActive();
  uint32_t sum = (p ? p->trafficCount() : 0) + detectProbeBytes() + bridgeBytesToAc() + bridgeBytesFromAc();
  uint32_t now = millis();
  if (sum != lastSum) {
    lastSum = sum;
    flashStart = now;
    lit = true;
  }
  // A flag and an elapsed time, not an end time: an old end time would read as ahead again half a millis() range later.
  if (lit && now - flashStart >= LED_FLASH_MS) lit = false;
  digitalWrite(ledPin, (lit != (cfg.led_inverted != 0)) ? HIGH : LOW);
}

static void buttonLoop() {
  if (buttonPin < 0) return;
  bool pressed = buttonPin == 16 ? digitalRead(buttonPin) == HIGH : digitalRead(buttonPin) == LOW;
  uint32_t now = millis();
  if (!pressed) { buttonDownSince = 0; return; }
  if (!buttonDownSince) buttonDownSince = now ? now : 1;
  if (now - buttonDownSince >= 10000) {
    configFactoryReset();
    scheduleReboot(200);
    buttonDownSince = 0;
  }
}

// The self clean record lives in the last four blocks of RTC user memory (safemode.cpp uses 96..100, diag.cpp
// 104..123). It survives reboots, so a night is not used twice. A power loss clears it; the date of the last sent
// start is therefore also in the settings (clean_sent_day), written once for each start. The settings also hold since
// when the schedule is in force (clean_armed_since), written when it is first used and after each change of it.
static const uint32_t RTC_CLEAN_OFFSET = 124;

static void cleanRestore() {
  CleanRecord r;
  if (ESP.rtcUserMemoryRead(RTC_CLEAN_OFFSET, reinterpret_cast<uint32_t *>(&r), sizeof(r)))
    cleanScheduler().restore(r);
}

// Once a second: the weekly self clean. While detection looks for a protocol that is not settled yet, the module that
// runs is only the one being listened for, so there is none to clean.
static void cleanLoop() {
  static uint32_t lastMs = 0;
  const uint32_t now = millis();
  if (now - lastMs < 1000) return;
  lastMs = now;
  AcProtocol *p = detectRunning() && cfg.proto_detected != 1 ? nullptr : protoActive();
  const uint32_t armed = cfg.clean_armed_since;
  const bool decided = cleanScheduler().tick(cfg, time(nullptr), p, detectRunning() || bridgeEnginePaused());
  // The schedule has just come into force: one flash write.
  if (cfg.clean_armed_since != armed)
    cleanScheduler().noteStored(configStoreCleanArmedSince(cfg, cfg.clean_armed_since));
  if (!decided) return;
  CleanRecord r = cleanScheduler().record();
  ESP.rtcUserMemoryWrite(RTC_CLEAN_OFFSET, reinterpret_cast<uint32_t *>(&r), sizeof(r));
  if (r.result == CLEAN_SENT && r.ok_day != cfg.clean_sent_day)
    cleanScheduler().noteStored(configStoreCleanSentDay(cfg, r.ok_day));
}

static MDNSResponder::hMDNSService mdnsService = nullptr;
static const char *mdnsProto = nullptr;  // the TXT "proto" value last set

static void setupOta() {
  ArduinoOTA.setPort(8266);
  ArduinoOTA.setHostname(cfg.hostname);
  if (cfg.ota_pass[0]) ArduinoOTA.setPassword(cfg.ota_pass);
  ArduinoOTA.setRebootOnSuccess(true);
  ArduinoOTA.onStart([]() {
    prepareForFlashWrite();
    // ArduinoOTA also takes filesystem images (ArduinoOTA.cpp:175-176). One would be written from the start of the
    // filesystem area, whose last sector holds settings copy B (config.cpp), and nothing here reads a filesystem.
    // onStart runs after Update.begin and before the first byte is received (ArduinoOTA.cpp:245-313); ending the
    // update here resets the Updater (Updater.cpp:222-231), so nothing is written and the error path reboots.
    if (ArduinoOTA.getCommand() == U_FS) Update.end(false);
  });
  // A gzip image is checked like a web upload once all of it is stored (ArduinoOTA.cpp: progress is reported after
  // the last write, before Update.end). A raw image has the MD5 that ArduinoOTA gives Updater (ArduinoOTA.cpp:267).
  ArduinoOTA.onProgress([](unsigned int done, unsigned int total) {
    if (done != total || !Update.isRunning() || !Update.isFinished()) return;
    const uint32_t start = imageStagingStart(total);
    if (!imageStagedIsGzip(start)) return;
    // Once discarded, ArduinoOTA's own Update.end() fails and it reports an error.
    if (imageCheckStaged(start, total, -1, ESP.getFlashChipRealSize(), ESP.getFlashChipMode())) discardUpdate();
  });
  ArduinoOTA.onError([](ota_error_t) {
    // The running image is untouched. Reboot only if services were stopped for a write (onStart): a refused
    // password or an image that does not fit leaves everything running.
    if (flashing) scheduleReboot(1000);
  });
  ArduinoOTA.begin(true);  // also starts mDNS with the hostname
  MDNS.addService("http", "tcp", 80);
  // The dongle's own service, for clients of the v1 API; TXT "proto" is kept current by mdnsLoop().
  mdnsService = MDNS.addService(nullptr, "minisplitbuddy", "tcp", 80);
  if (mdnsService) MDNS.addServiceTxt(mdnsService, "fw", FW_VERSION);
}

// TXT "proto": the active module's name, "none" while there is none. ArduinoOTA.handle() runs the responder.
static void mdnsLoop() {
  if (!mdnsService) return;
  const AcProtocol *p = apiProtocol();
  const char *name = p ? p->name() : "none";
  if (name == mdnsProto) return;  // name() returns the same literal every time
  mdnsProto = name;
  MDNS.addServiceTxt(mdnsService, "proto", name);  // replaces the value of an existing key
  MDNS.announce();
}

void setup() {
  gBootMode = safeModeBegin();  // first: crash-loop accounting
  diagBegin();                  // keeps the previous run's record, starts the loop-stall watchdog
  configLoad();
  if (gBootMode == BOOT_SAFE_DEFAULTS) configDefaults(cfg);  // not saved: stored settings stay for inspection
  netBegin();
  setupOta();
  webBegin();
  protoRegister(auxProtocol());
  protoRegister(mideaProtocol());
  protoRegister(haierProtocol());
  protoRegister(tclProtocol());
  if (gBootMode == BOOT_NORMAL) {
    cleanRestore();
    startProtocol();
    bridgeBegin();
    mqttBegin();
  }
  setupBoardPins();  // LED and factory-reset button work in safe mode too
}

void loop() {
  diagSetPhase(PH_OTA);
  ArduinoOTA.handle();
  diagSetPhase(PH_WEB);
  webLoop();
  apiLoop();
  mdnsLoop();
  diagSetPhase(PH_NET);
  netLoop();
  diagSetPhase(PH_SAFE);
  safeModeLoop();
  if (gBootMode == BOOT_NORMAL && !flashing) {
    diagSetPhase(PH_AUX);
    if (AcProtocol *p = protoActive()) p->loop();
    cleanLoop();
    diagSetPhase(PH_DETECT);
    detectLoop();
    diagSetPhase(PH_BRIDGE);
    bridgeLoop();
    diagSetPhase(PH_MQTT);
    mqttLoop();
  }
  diagSetPhase(PH_BUTTON);
  buttonLoop();
  diagSetPhase(PH_LED);
  ledLoop();
  diagLoop();
  if (rebootAt && (int32_t)(millis() - rebootAt) >= 0) {
    diagSetPhase(PH_REBOOT);
    diagRecordCause(CAUSE_REBOOT);
    mqttStop();
    delay(100);
    ESP.restart();
  }
}
