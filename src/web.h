// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// web.h - HTTP server: the pages (controls, settings, frame log, firmware update), reboot, safe-mode reboot,
// factory reset, JSON API.
//   GET  /  /settings  /log  /update     the pages of web/, gzipped; with them /app.css /app.js /settings.js
//                                        /update.js /log.js
//   POST /update                         (multipart, field "firmware"; see imagecheck.h) answers JSON
//   POST /reboot  /safemode  /factory    answer JSON
//   POST /update/check  /update/online?version=  /update/options?daily=&prerelease=   signed builds (online.h)
// A POST with an Origin header that does not match Host is answered with 403; on the signed builds so is one of
// /update... whose Host does not name the dongle (apiHostAllowed, api_core.h).
//   GET  /api/state        JSON state            POST /api/cmd   key=value pairs (see apiKeyCommand in apiv1.h)
//   GET  /api/config       JSON settings, passwords omitted;  POST /api/config  the changed fields
//   GET  /api/v1/settings  description of the settings (settings.h)
//   GET  /api/log          JSON frame log        POST /api/raw   type=<hex>&body=<hex bytes>
//   POST /api/reboot       POST /api/detect: detect the protocol
//   /api/v1/...            the brand-neutral API (apiv1.h)
#pragma once
#include <Arduino.h>
#include "acaux.h"
#include "safemode.h"

extern BootMode gBootMode;

void webBegin();
void webLoop();
bool webRestartPending();  // a good upload waits for its restart: no other update begins
bool webAuthOk();  // false after answering 401: a web user is set and the request has not logged in as it
// The state document of GET /api/state and MQTT <prefix>/state: device information, the neutral state under
// "climate", and the top-level keys that AUX scripts read, the ones firmware 1.0.2 abbreviated spelled out (power_limit,
// power_limit_value, vertical_louver, horizontal_louver): all of them with the AUX module, the common ones with
// another.
String stateJson();
// One key of the AUX command set into c. key: power, mode, temperature, fan, swing, vertical_louver,
// horizontal_swing, turbo, mute, sleep, fahrenheit, health, clean, display, mildew, power_limit, power_limit_value
// (the 1.0.2 spellings of apiCurrentKey() too). Values: ON/OFF/1/0/true/false, names as in stateJson.
bool parseCommandField(const String &key, const String &val, AcCommand &c, String &err);

// implemented in main.cpp
void scheduleReboot(uint32_t delayMs);
// Restart what the changed settings belong to (SET_APPLY_* of settings.h); nothing in safe mode.
void applySettings(uint8_t changed);
void prepareForFlashWrite();   // stop UART, AUX, bridge, MQTT before an OTA write
bool flashWriteActive();       // true from the start of an OTA or HTTP upload until the reboot
// Before the vault is saved for an update: event streams and TCP bridge clients hold memory the save and the update need.
void closeConnections();
void freeForOnlineJob();       // signed builds: an online check is about to connect; closes event streams if memory is short

// implemented in upload.cpp
void discardUpdate();          // give up a running or stored update, so that eboot installs nothing
uint32_t updateRoom();         // bytes a staged update may take
