// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ESP8266 side of ../wifi.h.
#pragma once
#include <ESP8266WiFi.h>

namespace hal::wifi {
HAL_INLINE bool connected() { return WiFi.status() == WL_CONNECTED; }
HAL_INLINE void persistent(bool on) { WiFi.persistent(on); }
HAL_INLINE void autoReconnect(bool on) { WiFi.setAutoReconnect(on); }
HAL_INLINE void hostname(const char *name) { WiFi.hostname(name); }
HAL_INLINE void stationMode(bool withAp) { WiFi.mode(withAp ? WIFI_AP_STA : WIFI_STA); }
HAL_INLINE void staticAddress(const uint8_t *ip, const uint8_t *gateway, const uint8_t *netmask, const uint8_t *dns) {
  IPAddress a(ip), gw(gateway), mask(netmask), d(dns);
  WiFi.config(a, gw, mask, d);
}
HAL_INLINE void dhcp() {
  WiFi.config(IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0));
}
HAL_INLINE void disconnect() { WiFi.disconnect(false); }
HAL_INLINE void join(const char *ssid, const char *pass) { WiFi.begin(ssid, pass); }
HAL_INLINE bool apStart(const char *ssid) { return WiFi.softAP(ssid); }
HAL_INLINE bool apStart(const char *ssid, const char *pass) { return WiFi.softAP(ssid, pass); }
HAL_INLINE void apStop() { WiFi.softAPdisconnect(true); }
HAL_INLINE int apClients() { return WiFi.softAPgetStationNum(); }
HAL_INLINE String apIpText() { return WiFi.softAPIP().toString(); }
HAL_INLINE String ssid() { return WiFi.SSID(); }
HAL_INLINE void addresses(uint8_t *ip, uint8_t *gateway, uint8_t *netmask, uint8_t *dns) {
  const IPAddress a[4] = {WiFi.localIP(), WiFi.gatewayIP(), WiFi.subnetMask(), WiFi.dnsIP(0)};
  uint8_t *const d[4] = {ip, gateway, netmask, dns};
  for (int k = 0; k < 4; k++)
    for (int i = 0; i < 4; i++) d[k][i] = a[k][i];
}
HAL_INLINE String secondDnsText() {
  const IPAddress second = WiFi.dnsIP(1);
  return second.isSet() ? second.toString() : String();
}
template <void (*Note)(uint8_t)> HAL_INLINE DisconnectHandler onDisconnect() {
  return WiFi.onStationModeDisconnected(
      [](const WiFiEventStationModeDisconnected &e) { Note(static_cast<uint8_t>(e.reason)); });
}
}
