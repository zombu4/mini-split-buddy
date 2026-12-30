// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// The part of detail/mimetable.h the parsers name.
#pragma once
#include <Arduino.h>

namespace mime {
enum type { txt };
struct Entry { const char *mimeType; };
static const Entry mimeTable[] = {{"text/plain"}};
inline String getContentType(const String &) { return String(mimeTable[txt].mimeType); }
}
