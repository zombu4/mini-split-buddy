// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// AmebaZ2 side of ../wifi.h on LibreTiny's WiFi library (wifi.cpp holds what needs state).
#pragma once
#include <WiFi.h>
#include "../station.h"

namespace hal::wifi {
void setHostname(const char *name);
void setStationMode(bool withAp);
void setStaticAddress(const uint8_t *ip, const uint8_t *gateway, const uint8_t *netmask, const uint8_t *dns);
void setDhcp();
void joinNetwork(const char *ssid, const char *pass);
bool startAp(const char *ssid, const char *pass);
void stopAp();
int apStations();
String secondDns();

HAL_INLINE bool connected() { return hal::station::isConnected(); }
// LibreTiny stores no credentials, and the SDK's fast reconnect, which would, is off (cores/realtek-ambz2/base/config/
// platform_opts.h, CONFIG_EXAMPLE_WLAN_FAST_CONNECT).
HAL_INLINE void persistent(bool) {}
// netmgr.cpp joins again itself. The SDK's own reconnect would run DHCP over a static address and race that join
// (wifi_conf.c, wifi_autoreconnect_thread), so it is turned off with every mode change (wifi.cpp).
HAL_INLINE void autoReconnect(bool) {}
HAL_INLINE void hostname(const char *name) { setHostname(name); }
HAL_INLINE void stationMode(bool withAp) { setStationMode(withAp); }
HAL_INLINE void staticAddress(const uint8_t *ip, const uint8_t *gateway, const uint8_t *netmask, const uint8_t *dns) {
  setStaticAddress(ip, gateway, netmask, dns);
}
HAL_INLINE void dhcp() { setDhcp(); }
HAL_INLINE void disconnect() { WiFi.disconnect(false); }
HAL_INLINE void join(const char *ssid, const char *pass) { joinNetwork(ssid, pass); }  // empty pass: open (wifi.cpp)
HAL_INLINE bool apStart(const char *ssid) { return startAp(ssid, nullptr); }
HAL_INLINE bool apStart(const char *ssid, const char *pass) { return startAp(ssid, pass); }
HAL_INLINE void apStop() { wifi::stopAp(); }
HAL_INLINE int apClients() { return apStations(); }
HAL_INLINE String apIpText() {
  const IPAddress a = WiFi.softAPIP();
  return String(a[0]) + "." + String(a[1]) + "." + String(a[2]) + "." + String(a[3]);
}
HAL_INLINE String ssid() { return WiFi.SSID(); }
HAL_INLINE void addresses(uint8_t *ip, uint8_t *gateway, uint8_t *netmask, uint8_t *dns) {
  const IPAddress a[4] = {WiFi.localIP(), WiFi.gatewayIP(), WiFi.subnetMask(), WiFi.dnsIP()};
  uint8_t *const d[4] = {ip, gateway, netmask, dns};
  for (int k = 0; k < 4; k++)
    for (int i = 0; i < 4; i++) d[k][i] = a[k][i];
}
HAL_INLINE String secondDnsText() { return secondDns(); }
template <void (*Note)(uint8_t)> HAL_INLINE DisconnectHandler onDisconnect() {
  return WiFi.onEvent(
      [](EventId, EventInfo info) { Note(static_cast<uint8_t>(info.wifi_sta_disconnected.reason)); },
      ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
}
}
