// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// AmebaZ2 side of ../ota_policy.h.
#pragma once
#include <cstring>
#include "boot_guard.h"

namespace hal::ota_policy {
// Without a web login any client of the network could replace the firmware.
HAL_INLINE const char *uploadRefusal(const Config &c) { return c.web_user[0] ? nullptr : "set a web login first"; }
template <class Server> HAL_INLINE bool checkOnly(Server &s) { return s.hasArg("check"); }
HAL_INLINE const char *checkedText() {
  return ambz2guard::uploadWasCheckOnly() ? "the file checks out; nothing was written" : nullptr;
}
HAL_INLINE bool settingsLocked() { return ambz2guard::locked(); }
HAL_INLINE const char *settingsRefusal() {
  return ambz2guard::locked() ? "the new firmware is on trial: settings are locked until it has run healthy for 10 "
                                "minutes"
                              : nullptr;
}
HAL_INLINE void liftSettingsLock() { ambz2guard::liftLock(); }
// Compiled defaults would leave a remote dongle with no network but its own hotspot: the stored network and web
// login are kept, everything else is the default.
HAL_INLINE void sixCrashDefaults(Config &c) {
  Config stored = c;
  configDefaults(c);
  memcpy(c.wifi_ssid, stored.wifi_ssid, sizeof(c.wifi_ssid));
  memcpy(c.wifi_pass, stored.wifi_pass, sizeof(c.wifi_pass));
  memcpy(c.hostname, stored.hostname, sizeof(c.hostname));
  memcpy(c.web_user, stored.web_user, sizeof(c.web_user));
  memcpy(c.web_pass, stored.web_pass, sizeof(c.web_pass));
  c.static_ip = stored.static_ip;
  memcpy(c.ip, stored.ip, sizeof(c.ip));
  memcpy(c.gateway, stored.gateway, sizeof(c.gateway));
  memcpy(c.netmask, stored.netmask, sizeof(c.netmask));
  memcpy(c.dns, stored.dns, sizeof(c.dns));
}
HAL_INLINE void bootStep() { ambz2guard::bootStep(); }
HAL_INLINE void loopStep() { ambz2guard::loopStep(); }
HAL_INLINE void appendInfo(std::string &json) { ambz2guard::appendInfo(json); }
}
