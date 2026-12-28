// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// netmgr.h - WiFi station with fallback access point, static IP option, NTP.
// Order: stored credentials (20 s), compiled credentials (20 s, if different), then the AP comes up while the
// station keeps retrying every 60 s. The AP goes down 30 s after the station connects, unless ap_always is set.
#pragma once
#include <Arduino.h>

void netBegin();
void netLoop();
bool netStaConnected();
bool netApActive();
String netApSsid();
String netStatusText();
