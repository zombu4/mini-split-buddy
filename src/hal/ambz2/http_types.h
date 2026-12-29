// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// AmebaZ2 types of ../http.h: LibreTiny's WebServer library, writing its replies in waiting pieces (paced_server.h).
#pragma once
#include "paced_server.h"

namespace hal::http {
using Server = PacedServer;
using Upload = ::HTTPUpload;
}
