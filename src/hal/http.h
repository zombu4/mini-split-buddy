// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// http.h - the HTTP server. Server and Upload have the Arduino WebServer methods (on, send, send_P, arg, header,
// authenticate, requestAuthentication, sendContent, upload, client); what differs goes through the functions here.
#pragma once
#include <cstdint>
#include "inline.h"
#include "http_types.h"

namespace hal::http {
template <void (*Note)()> HAL_INLINE void onRequest(Server &s);  // calls Note for every request the server takes
HAL_INLINE void collectOriginHeaders(Server &s);                 // keep the Origin and Host request headers
HAL_INLINE uint32_t requestLength(const Upload &u);              // bytes of the request that carries the upload
}

#include "http_inl.h"
