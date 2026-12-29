// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// autoname.h - the host name follows the protocol: "minisplitbuddy-<chip id>" until a protocol is settled, then
// "<protocol>-<chip id>". A name the user set, one compiled in (DEFAULT_HOSTNAME) included, is never changed. The setup
// hotspot keeps "minisplitbuddy-<chip id>" (config.h, defaultApSsid).
#pragma once
#include "config.h"
#include "proto/protocol.h"

const size_t DEVICE_NAME_MAX = 24;  // "minisplitbuddy-123456" and its NUL fit

// "<prefix>-<chip id>"
void chipName(char (&out)[DEVICE_NAME_MAX], const char *prefix);

// The name a settled protocol gives; "" for PROTO_NONE and unknown ids.
String defaultDeviceNameFor(ProtoId id);

// Rename c to the name of its settled protocol if it still carries a name the firmware gave it. The MQTT base topic,
// and with it every Home Assistant unique id, is the host name while mqtt_prefix is empty (settingsMqttBase), so an
// empty prefix is set to the old name first. True when c changed; the caller stores it.
bool autoNameApply(Config &c);
