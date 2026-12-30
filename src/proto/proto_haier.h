// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// proto_haier.h - the Haier UART protocol (smartAir2 and hOn command sets) as a protocol module behind AcProtocol.
// Frames: haier_frame.h; link driver: proto_haier.cpp. The command set is cfg.haier_variant, read at begin().
#pragma once
#include "registry.h"

extern const ProtoModule haierModule;  // the Haier module (registry.h)
