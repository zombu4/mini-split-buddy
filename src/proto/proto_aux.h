// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// proto_aux.h - the AUX engine (acaux.h) as a protocol module behind AcProtocol.
#pragma once
#include "protocol.h"

AcProtocol &auxProtocol();  // the single AUX module

// Whether the weekly self clean may switch a running AUX unit off and set it back afterwards. Off, and nothing in the
// firmware sets it: that the status "clean" bit returns to 0 at the end of a clean has not been logged on an AUX unit
// (resolution B5 in .superpowers/sdd/2026-12-27-mini-split-buddy/midea-props-design.md). While off, a running AUX unit
// is left alone. The host tests switch it on.
extern bool auxRestoreEnabled;
