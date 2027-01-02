// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// station.h - what the Wi-Fi station connection is, for reading (wifi.h changes it).
#pragma once
#include "inline.h"
#include "station_types.h"

namespace hal::station {
HAL_INLINE bool isConnected();
HAL_INLINE int rssi();      // dBm
HAL_INLINE bool sleepOff();  // the radio runs with no sleep mode
HAL_INLINE Ip localIp();    // four bytes by index
HAL_INLINE String localIpText();
}

#include "station_inl.h"
