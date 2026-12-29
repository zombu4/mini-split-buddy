// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// AmebaZ2 types of ../http.h: LibreTiny's WebServer library.
#pragma once
#include <WebServer.h>

namespace hal::http {
using Server = ::WebServer;
using Upload = ::HTTPUpload;
}
