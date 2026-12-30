// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// mqtt.h - optional MQTT client with Home Assistant discovery (climate entity, sensors, switches).
// Topics (prefix = cfg.mqtt_prefix; empty means the hostname, settingsMqttBase in settings.h):
//   <prefix>/availability     "online" / "offline" (retained, last will)
//   <prefix>/state            JSON state (retained), same document as GET /api/state
//   <prefix>/set/<key>        commands, keys as in POST /api/cmd (mode, temperature, fan, swing, power, ...)
//   <prefix>/error            why the last refused command was refused (not retained)
// Discovery is built from the active module's capabilities, set point limits and extras (apiDiscovery).
#pragma once
#include <Arduino.h>

void mqttBegin();
void mqttStop();
void mqttRelease();  // mqttStop(), then the client's buffer and the kept texts go; only before the restart of an update
void mqttLoop();
bool mqttConnected();
void mqttPublishStateSoon();
