// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ESP8266 side of ../station.h.
#pragma once
#include <ESP8266WiFi.h>

namespace hal::station {
HAL_INLINE bool isConnected() { return WiFi.isConnected(); }
HAL_INLINE int rssi() { return WiFi.RSSI(); }
HAL_INLINE bool sleepOff() { return WiFi.getSleepMode() == WIFI_NONE_SLEEP; }
HAL_INLINE Ip localIp() { return WiFi.localIP(); }
HAL_INLINE String localIpText() { return WiFi.localIP().toString(); }
}
