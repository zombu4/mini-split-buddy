// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// proto_midea.h - the Midea UART protocol (Midea, MRCOOL, Electrolux, Carrier and other units on the same protocol)
// as a protocol module behind AcProtocol. Frames: midea_frame.h; link driver: proto_midea.cpp.
#pragma once
#include "protocol.h"

AcProtocol &mideaProtocol();  // the single Midea module

// Fan and swing values received in status replies that are outside the protocol's lists, counted since start.
uint32_t mideaUnknownFields();
