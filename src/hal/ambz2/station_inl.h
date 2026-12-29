// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// AmebaZ2 side of ../station.h.
#pragma once
#include <WiFi.h>

namespace hal::station {
// status() reports the association; the address comes with DHCP.
HAL_INLINE bool isConnected() { return WiFi.status() == WL_CONNECTED && WiFi.localIP()[0] != 0; }
HAL_INLINE int rssi() { return WiFi.RSSI(); }
HAL_INLINE Ip localIp() { return WiFi.localIP(); }
HAL_INLINE String localIpText() {
  const IPAddress a = WiFi.localIP();
  return String(a[0]) + "." + String(a[1]) + "." + String(a[2]) + "." + String(a[3]);
}
}
