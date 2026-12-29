// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// AmebaZ2 types of ../wifi.h.
#pragma once
#include <WiFi.h>

namespace hal::wifi {
using DisconnectHandler = uint16_t;  // WiFiClass::onEvent's id; the handler stays registered
}
