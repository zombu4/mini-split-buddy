// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// apiv1.h - the versioned local API: brand-neutral state, capabilities and commands of the active protocol module.
//   GET  /api/v1/info          name, firmware, build id, protocol, detection status, self clean schedule, update room
//   GET  /api/v1/state         neutral state + extras
//   GET  /api/v1/capabilities  modes, fan, swing, set point limits, extras
//   POST /api/v1/command       JSON object or form fields: mode, target, fan, swing, power and the extras
//   GET  /api/v1/events        Server-Sent Events: one "state" event per state change, at most 2 clients; a third
//                              one takes the place of the oldest
// While no module is active (also during a detection sweep) the state says so and commands get HTTP 409.
#pragma once
#include "api_core.h"
#include <Arduino.h>
#include "hal/http.h"

void apiBegin(hal::http::Server &s);  // register the routes
void apiLoop();                      // serve the event streams; call on every loop() pass
void apiStop();                      // close the event streams (before a flash write)
// Before an online check connects: resets event streams, the oldest first, until the memory has room for the check with
// the ones left (hal::tls::streamsFit), and holds those.
void apiMakeRoom();

const char *apiBuildId();   // the git short hash of the build, else its date and time
AcProtocol *apiProtocol();  // the running module; nullptr while there is none or a detection sweep runs
String climateJson();       // the neutral state document

// A command from the key / value pairs of POST /api/cmd and of MQTT <prefix>/set/<key>. Returns the HTTP status:
// 200 queued, 400 not understood, 409 refused; err says why. With the AUX module all keys of parseCommandField()
// are taken as before; with another module the keys of /api/v1/command.
int apiKeyCommand(const std::vector<JsonField> &fields, String &err);
const char *apiLastError();  // why the last refused command was refused; "" if none was refused since the last one taken
