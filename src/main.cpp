// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// main.cpp - Mini Split Buddy firmware (ESP8266): protocol modules and detection, raw TCP bridge, web UI, MQTT, OTA.
// Update paths that are always available, in normal and in safe mode:
//   - HTTP upload at /update (web UI)
//   - ArduinoOTA on port 8266
// Both are serviced first in every loop() pass; the UART side is stopped before any flash write.
#include <Arduino.h>
#include "hal/gpio.h"
#include "hal/http.h"
#include "hal/mdns.h"
#include "hal/ntp.h"
#include "hal/ota.h"
#include "hal/retain.h"
#include "hal/sys.h"
#include "hal/wallclock.h"
#include "hal/wifi.h"
#include "acaux.h"
#include "acuart.h"
#include "apiv1.h"
#include "boot.h"
#include "bridge.h"
#include "cleansched.h"
#include "cloud.h"
#include "config.h"
#include "diag.h"
#include "mqtt.h"
#include "netmgr.h"
#include "hal/tls.h"
#include "online.h"
#include "signing.h"
#include "proto/proto_aux.h"
#include "proto/proto_haier.h"
#include "proto/proto_midea.h"
#include "proto/proto_tcl.h"
#include "proto/registry.h"
#include "protodetect.h"
#include "safemode.h"
#include "settings.h"
#include "upload.h"
#include "web.h"
#include <memory>

// ArduinoOTA calls Update.begin() before its onStart, so every Update.begin() comes this way (-Wl,--wrap,
// platformio.ini): the cloud link gives its memory back before the update takes any.
class UpdaterClass;
extern "C" bool __real__ZN12UpdaterClass5beginEjiih(UpdaterClass *self, size_t size, int command, int ledPin,
                                                    uint8_t ledOn);
extern "C" bool __wrap__ZN12UpdaterClass5beginEjiih(UpdaterClass *self, size_t size, int command, int ledPin,
                                                    uint8_t ledOn) {
  cloudPause();
  return __real__ZN12UpdaterClass5beginEjiih(self, size, command, ledPin, ledOn);
}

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
  if (ledPin >= 0) hal::gpio::release(ledPin);
  if (buttonPin >= 0) hal::gpio::release(buttonPin);
  // With the swapped UART a pin on GPIO1 / GPIO3 is not used (settings.h): a floating button input there could read
  // as held and erase the settings.
  ledPin = settingsBoardPin(cfg.uart_mode, cfg.led_pin);
  buttonPin = settingsBoardPin(cfg.uart_mode, cfg.button_pin);
  if (ledPin >= 0) {
    hal::gpio::output(ledPin);
    hal::gpio::write(ledPin, cfg.led_inverted);
  }
  if (buttonPin >= 0) hal::gpio::buttonInput(buttonPin);
  buttonDownSince = 0;
}

// Run the detected protocol's module; if none has been detected, search for one (protodetect.h).
// protoActivate ends the running module first, then opens the UART with the new module's line settings.
static void startProtocol() {
  detectStop();
  ProtoId id = static_cast<ProtoId>(cfg.protocol);
  if (cfg.proto_detected == 1 && protoRegistered(id)) protoActivate(id);
  else detectStart(false);
}

bool flashWriteActive() { return flashing; }

void closeConnections() {
  bridgeDropForUpdate();
  apiStop();
}

// At once and not on the next apiLoop() pass: onlineLoop() runs right after it and opens the TLS connection. A TCP bridge
// client stays: a check writes nothing (tls_budget.h, BRIDGE_HELD). Event streams stay too where the memory has room.
void freeForOnlineJob() {
  if (hal::http::TAKES_BUSY_REQUESTS) apiMakeRoom();
}

void prepareForFlashWrite() {
  flashing = true;
  configHoldWrites(true);  // no settings write until the reboot that ends every upload
  diagPause(true);  // an upload may hold loop() in one handler for a long time
  bridgeDropForUpdate();  // first: what its client has sent still goes to the unit
  detectStop();
  apiStop();
  cloudPause();
  mqttRelease();
  bridgeStop();
  protoActivate(PROTO_NONE);  // ends the running module
  auxLogRelease();            // every path from here ends in a restart
  acUartEnd();
}

void applySettings(uint8_t changed) {
  // The clock's zone restarts nothing, so it also follows in safe mode.
  if (changed & SET_APPLY_TIME) hal::ntp::setZone(cfg.time_zone);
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
  hal::gpio::write(ledPin, lit != (cfg.led_inverted != 0));
}

static void buttonLoop() {
  if (buttonPin < 0) return;
  bool pressed = hal::gpio::buttonPressed(buttonPin);
  uint32_t now = millis();
  if (!pressed) { buttonDownSince = 0; return; }
  if (!buttonDownSince) buttonDownSince = now ? now : 1;
  if (now - buttonDownSince >= 10000) {
    onlineCancel("a factory reset was asked for");  // the reset's save needs the memory an online job holds
    discardUpdate();  // before any erase: eboot must hold no command for an image the reset could write into
    cloudStop();      // nothing of the link is written back after the erase
    factoryReset();
    scheduleReboot(200);
    buttonDownSince = 0;
  }
}

static void cleanRestore() {
  CleanRecord r;
  if (hal::retain::readCleanRecord(r)) cleanScheduler().restore(r);
  CleanRun run = {};
  if (hal::retain::readCleanRun(run)) cleanScheduler().resume(run);
}

// Once a second: the weekly self clean. While detection looks for a protocol that is not settled yet, the module that
// runs is only the one being listened for, so there is none to clean.
static void cleanLoop() {
  static uint32_t lastMs = 0;
  const uint32_t now = millis();
  if (now - lastMs < 1000) return;
  lastMs = now;
  AcProtocol *p = detectRunning() && cfg.proto_detected != 1 ? nullptr : protoActive();
  // A TCP bridge client owns the line: what it does with the unit is a user's command.
  if (bridgeEnginePaused()) cleanScheduler().userCommand();
  const uint32_t armed = cfg.clean_armed_since;
  const bool decided = cleanScheduler().tick(cfg, hal::wallclock::now(), p, detectRunning() || bridgeEnginePaused());
  // The schedule has just come into force: one flash write.
  if (cfg.clean_armed_since != armed)
    cleanScheduler().noteStored(configStoreCleanArmedSince(cfg, cfg.clean_armed_since));
  if (cleanScheduler().takeRunChanged()) {
    CleanRun run = cleanScheduler().run();
    hal::retain::writeCleanRun(run);
  }
  if (!decided) return;
  CleanRecord r = cleanScheduler().record();
  hal::retain::writeCleanRecord(r);
  if (r.result == CLEAN_SENT && r.ok_day != cfg.clean_sent_day)
    cleanScheduler().noteStored(configStoreCleanSentDay(cfg, r.ok_day));
}

static hal::mdns::Service mdnsService = nullptr;
static const char *mdnsProto = nullptr;  // the TXT "proto" value last set

// The running image is untouched by a failed network update. Reboot only if services were stopped for a write
// (otaStarted, upload.h): a refused password or an image that does not fit leaves everything running.
static void otaFailed() {
  if (flashWriteActive()) scheduleReboot(1000);
}

static void setupOta() {
  // With the compiled defaults of six crash resets running, the password is the stored record's.
  std::unique_ptr<Config> stored;
  const Config *login = &cfg;
  if (gBootMode == BOOT_SAFE_DEFAULTS) {
    stored.reset(new Config);
    if (configReadStored(*stored)) login = stored.get();
  }
  // upload.h: otaStarted() refuses a filesystem image, the vault and a stored gzip image.
  hal::ota::begin<otaStarted, otaProgress, otaFailed>(cfg.hostname, configOtaPassword(*login));
  hal::mdns::begin(cfg.hostname);
  hal::mdns::addHttpService(80);
  // The dongle's own service, for clients of the v1 API; TXT "proto" is kept current by mdnsLoop().
  mdnsService = hal::mdns::addService("minisplitbuddy", 80);
  if (mdnsService) hal::mdns::setText(mdnsService, "fw", FW_VERSION);
}

// A new host name takes effect without a restart (a rename after protocol detection; a name typed in Settings restarts
// the dongle anyway). hal::wifi::hostname renews the DHCP request, hal::mdns::rename renames the announced services,
// and MQTT connects again with the unchanged base topic so that discovery carries the new device name.
static char appliedName[sizeof(Config::hostname)] = "";

static void nameLoop() {
  if (rebootAt || flashing || gBootMode != BOOT_NORMAL || !strcmp(appliedName, cfg.hostname)) return;
  memcpy(appliedName, cfg.hostname, sizeof(appliedName));
  hal::wifi::hostname(cfg.hostname);
  hal::mdns::rename(cfg.hostname);
  hal::mdns::announce();
  mqttBegin();
}

// TXT "proto": the active module's name, "none" while there is none.
static void mdnsLoop() {
  if (!mdnsService) return;
  const AcProtocol *p = apiProtocol();
  const char *name = p ? p->name() : "none";
  if (name == mdnsProto) return;  // name() returns the same literal every time
  mdnsProto = name;
  hal::mdns::setText(mdnsService, "proto", name);  // replaces the value of an existing key
  hal::mdns::announce();
}

void setup() {
  gBootMode = safeModeBegin();  // first: crash-loop accounting
  diagBegin();                  // keeps the previous run's record, starts the loop-stall watchdog
  gBootMode = bootSettings(gBootMode);
  memcpy(appliedName, cfg.hostname, sizeof(appliedName));
  cloudBegin();  // reads the link's record, and ends the link if the Wi-Fi network name has changed
  hal::tls::holdStack();  // before anything else takes from the heap: every update path then has its stack
  auxLogBegin();  // at a fixed point, at the low end of the heap, before the network code takes from it
  netBegin();
  setupOta();
  webBegin();
  signingBegin();  // the one start a request to switch "Require signed firmware" off counts for
  onlineBegin();
  protoRegister(auxModule);
  protoRegister(mideaModule);
  protoRegister(haierModule);
  protoRegister(tclModule);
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
  // ArduinoOTA calls Update.begin() before onStart, which would end a download's update or a pending install.
  if (!onlineActive() && !webRestartPending())
  hal::ota::handle();
  hal::mdns::handle();
  diagSetPhase(PH_WEB);
  webLoop();
  apiLoop();
  onlineLoop();
  signingLoop();
  nameLoop();
  mdnsLoop();
  diagSetPhase(PH_NET);
  netLoop();
  auxSetNetworkUp(netStaConnected());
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
    cloudLoop();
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
    hal::sys::restart();
  }
}
