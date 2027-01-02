// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// netmgr.cpp - WiFi management (see netmgr.h for the connection order).
#include "netmgr.h"
#include "config.h"
#include "build_defaults.h"
#include "diag.h"
#include "web.h"
#include "hal/ntp.h"
#include "hal/station.h"
#include "hal/wifi.h"

static const char COMPILED_SSID[] = DEFAULT_WIFI_SSID;  // from build_defaults.h / secrets.h; empty = none
static const char COMPILED_PASS[] = DEFAULT_WIFI_PASS;
static const uint32_t TRY_MS = 20000;
static const uint32_t RETRY_MS = 60000;
static const uint32_t AP_OFF_AFTER_MS = 30000;
static const uint32_t NET_WD_MS = 600000;   // station down this long with nobody on the AP: restart

enum Phase : uint8_t { P_STORED, P_COMPILED, P_FALLBACK };
static Phase phase = P_STORED;
static uint32_t phaseStart = 0;
static uint32_t lastRetry = 0;
static uint32_t connectedSince = 0;
static bool apOn = false;
static bool ntpStarted = false;
static String apName;
static uint32_t lastUp = 0;                 // millis() at boot and whenever the station was connected
static hal::wifi::DisconnectHandler discHandler;

static void applyIp() {
  if (cfg.static_ip) {
    hal::wifi::staticAddress(cfg.ip, cfg.gateway, cfg.netmask, cfg.dns);
  } else {
    hal::wifi::dhcp();
  }
}

static void startSta(const char *ssid, const char *pass) {
  hal::wifi::disconnect();
  applyIp();
  hal::wifi::join(ssid, pass);
}

static void startAp() {
  if (apOn) return;
  hal::wifi::stationMode(true);
  apName = cfg.ap_ssid[0] ? String(cfg.ap_ssid) : defaultApSsid();
  size_t pl = strlen(cfg.ap_pass);
  bool ok = (pl >= 8 && pl <= 63) ? hal::wifi::apStart(apName.c_str(), cfg.ap_pass)
                                  : hal::wifi::apStart(apName.c_str());
  apOn = ok;
}

static void stopAp() {
  if (!apOn) return;
  hal::wifi::apStop();
  hal::wifi::stationMode(false);
  apOn = false;
}

void netBegin() {
  hal::ntp::setZone(cfg.time_zone);  // before the clock is set, so that local time is right as soon as it is
  hal::wifi::persistent(false);      // do not write credentials to the SDK flash area on every begin()
  hal::wifi::autoReconnect(true);
  hal::wifi::hostname(cfg.hostname);
  hal::wifi::stationMode(cfg.ap_always);
  if (cfg.ap_always) startAp();
  phase = P_STORED;
  phaseStart = millis();
  lastUp = millis();
  discHandler = hal::wifi::onDisconnect<diagNoteDisconnect>();
  startSta(cfg.wifi_ssid, cfg.wifi_pass);
}

void netLoop() {
  uint32_t now = millis();
  hal::wifi::fullPower();  // the SDK's reconnects do not pass through stationMode()
  diagSetNet(static_cast<uint8_t>(phase), apOn);
  if (hal::wifi::connected()) {
    lastUp = now;
    if (!connectedSince) connectedSince = now;
    if (!ntpStarted && cfg.ntp_server[0]) {
      hal::ntp::start(cfg.time_zone, cfg.ntp_server);
      ntpStarted = true;
    }
    if (apOn && !cfg.ap_always && now - connectedSince > AP_OFF_AFTER_MS) stopAp();
    return;
  }
  if (now - lastUp >= NET_WD_MS && hal::wifi::apClients() == 0 && !flashWriteActive()) {
    // Ten minutes without the station and nobody on the fallback AP: a restart brings WiFi up from scratch.
    lastUp = now;  // scheduleReboot fires on a later loop pass
    diagRecordCause(CAUSE_NET_WATCHDOG);
    scheduleReboot(100);
    return;
  }
  if (connectedSince) {
    // the link just dropped: give the automatic reconnect a full try period before switching credentials
    connectedSince = 0;
    phase = P_STORED;
    phaseStart = now;
    hal::wifi::join(cfg.wifi_ssid, cfg.wifi_pass);
    return;
  }
  switch (phase) {
    case P_STORED:
      if (now - phaseStart > TRY_MS) {
        bool same = COMPILED_SSID[0] == 0 ||
                    (strcmp(cfg.wifi_ssid, COMPILED_SSID) == 0 && strcmp(cfg.wifi_pass, COMPILED_PASS) == 0);
        if (!same) {
          phase = P_COMPILED;
          phaseStart = now;
          startSta(COMPILED_SSID, COMPILED_PASS);
        } else {
          phase = P_FALLBACK;
          startAp();
          lastRetry = now;
        }
      }
      break;
    case P_COMPILED:
      if (now - phaseStart > TRY_MS) {
        phase = P_FALLBACK;
        startAp();
        lastRetry = now;
      }
      break;
    case P_FALLBACK:
      if (!apOn) startAp();
      if (now - lastRetry > RETRY_MS) {
        lastRetry = now;
        // alternate between stored and compiled credentials (stored only when none are compiled in)
        static bool useCompiled = false;
        useCompiled = COMPILED_SSID[0] ? !useCompiled : false;
        if (useCompiled) startSta(COMPILED_SSID, COMPILED_PASS);
        else startSta(cfg.wifi_ssid, cfg.wifi_pass);
      }
      break;
  }
}

bool netStaConnected() { return hal::wifi::connected(); }
bool netApActive() { return apOn; }
String netApSsid() { return apName; }

String netStatusText() {
  String s;
  if (netStaConnected()) {
    s = "connected to " + hal::wifi::ssid() + ", " + hal::station::localIpText() + ", RSSI " +
        String(hal::station::rssi()) + " dBm";
  } else {
    s = F("station not connected");
  }
  if (apOn) s += ", AP " + apName + " at " + hal::wifi::apIpText();
  return s;
}
