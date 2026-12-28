// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// proto_tcl.h - the TCL UART protocol as a protocol module behind AcProtocol. Frames: tcl_frame.h; link driver:
// proto_tcl.cpp.
#pragma once
#include "protocol.h"

AcProtocol &tclProtocol();  // the single TCL module
