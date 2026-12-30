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
// Answer with code, Content-Type type and the len bytes at data (a file in flash), after the headers already set.
HAL_INLINE void sendFlashBody(Server &s, int code, const char *type, const uint8_t *data, size_t len);
// While busy: true where the platform then takes the requests away from the server (TAKES_BUSY_REQUESTS), handing each
// connection to answer and closing it; the caller then leaves the server alone. Called on every pass, busy or not.
template <class Answer> HAL_INLINE bool serveBusy(Server &s, bool busy, Answer answer);
}

#include "http_inl.h"
