// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ota_policy.h - what the platforms do differently around updates over the network: who may upload, the settings lock
// of an image on trial, the settings of the six-crash stage, the steps of the boot guard. The ESP8266 has none of it:
// its side returns what the firmware did before these calls existed.
#pragma once
#include <string>
#include "../config.h"
#include "inline.h"

namespace hal::ota_policy {
HAL_INLINE const char *uploadRefusal(const Config &c);  // why an upload is refused whoever sends it, nullptr if not
template <class Server> HAL_INLINE bool checkOnly(Server &s);  // the request asks for a check without writing
HAL_INLINE const char *checkedText();  // after uploadTake(): the answer to a check that passed, else nullptr
HAL_INLINE bool settingsLocked();      // settings are not written
HAL_INLINE const char *settingsRefusal();  // why a save or a reset over the network is refused, nullptr if not
HAL_INLINE void liftSettingsLock();        // the factory reset button
HAL_INLINE void sixCrashDefaults(Config &c);  // c (the stored settings) for a boot after six crashes
HAL_INLINE void bootStep();                // between the steps of setup()
HAL_INLINE void loopStep();                // end of loop()
HAL_INLINE void appendInfo(std::string &json);  // members of /api/v1/info
}

#include "ota_policy_inl.h"
