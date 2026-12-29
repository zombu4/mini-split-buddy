// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ESP8266 side of ../ota_policy.h.
#pragma once

namespace hal::ota_policy {
HAL_INLINE const char *uploadRefusal(const Config &) { return nullptr; }
template <class Server> HAL_INLINE bool checkOnly(Server &) { return false; }
HAL_INLINE const char *checkedText() { return nullptr; }
HAL_INLINE bool settingsLocked() { return false; }
HAL_INLINE const char *settingsRefusal() { return nullptr; }
HAL_INLINE void liftSettingsLock() {}
HAL_INLINE void sixCrashDefaults(Config &c) { configDefaults(c); }
HAL_INLINE void bootStep() {}
HAL_INLINE void loopStep() {}
HAL_INLINE void appendInfo(std::string &) {}
}
