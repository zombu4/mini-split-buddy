// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// proto_midea.h - the Midea UART protocol (Midea, MRCOOL, Electrolux, Carrier and other units on the same protocol)
// as a protocol module behind AcProtocol. Frames: midea_frame.h; link driver: proto_midea.cpp.
#pragma once
#include "registry.h"

extern const ProtoModule mideaModule;  // the Midea module (registry.h)

// Sizes of the module's text buffers, both with the closing NUL: the last_error text and the whole extrasJson()
// document. test_midea.cpp builds the longest document and checks that it fits.
static const size_t MIDEA_ERROR_MAX = 128;
static const size_t MIDEA_EXTRAS_MAX = 512;

// Fan and swing values received in status replies that are outside the protocol's lists, counted since start.
uint32_t mideaUnknownFields();
