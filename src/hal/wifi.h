// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// wifi.h - running the Wi-Fi station and the access point (netmgr.cpp).
#pragma once
#include "inline.h"
#include "wifi_types.h"

namespace hal::wifi {
HAL_INLINE bool connected();  // the station has joined and has an address
HAL_INLINE void persistent(bool on);
HAL_INLINE void autoReconnect(bool on);
HAL_INLINE void hostname(const char *name);
HAL_INLINE void stationMode(bool withAp);  // the access point runs beside the station, or does not; radio at full power
HAL_INLINE void fullPower();               // puts the no-sleep mode back if anything changed it
HAL_INLINE void staticAddress(const uint8_t *ip, const uint8_t *gateway, const uint8_t *netmask, const uint8_t *dns);
HAL_INLINE void dhcp();
HAL_INLINE void disconnect();
HAL_INLINE void join(const char *ssid, const char *pass);
HAL_INLINE bool apStart(const char *ssid);
HAL_INLINE bool apStart(const char *ssid, const char *pass);
HAL_INLINE void apStop();
HAL_INLINE int apClients();
HAL_INLINE String apIpText();
HAL_INLINE String ssid();
HAL_INLINE void addresses(uint8_t *ip, uint8_t *gateway, uint8_t *netmask, uint8_t *dns);  // those in use
HAL_INLINE String secondDnsText();  // "" if there is none
// Calls Note with the reason code of every lost station connection, for as long as the returned handle lives.
template <void (*Note)(uint8_t)> HAL_INLINE DisconnectHandler onDisconnect();
}

#include "wifi_inl.h"
