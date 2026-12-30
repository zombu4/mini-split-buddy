// Mini Split Buddy - added by the Mini Split Buddy authors on 2026-12-29 under the licence of the library it belongs
// to, LGPL 2.1 or later (licenses/LGPL-2.1.txt).
#pragma once

// The limits of the request parser (Parsing-impl.h).
#ifndef WEBSERVER_MAX_POST_ARGS
#define WEBSERVER_MAX_POST_ARGS 32  // multipart fields that are not files
#endif
#ifndef MSB_MAX_ARGS
#define MSB_MAX_ARGS 64             // query and URL-encoded arguments
#endif
#ifndef MSB_MAX_BOUNDARY
#define MSB_MAX_BOUNDARY 70         // RFC 2046
#endif
#ifndef MSB_MAX_LINE
#define MSB_MAX_LINE 2048           // request line, header line, part line
#endif
#ifndef MSB_MAX_BODY
#define MSB_MAX_BODY 4096           // a body that is not multipart; also all multipart field values together
#endif
#ifndef MSB_IDLE_MS
#define MSB_IDLE_MS 5000            // longest wait for the next byte
#endif
#ifndef MSB_HEAD_MS
#define MSB_HEAD_MS 10000           // from the start of the request: request line, headers, body, fields
#endif
#ifndef MSB_FILE_MS
#define MSB_FILE_MS 30000           // from the same start: a request with a file whose upload was not accepted
#endif
#ifndef MSB_LONG_MS
#define MSB_LONG_MS 600000          // an accepted upload
#endif
#ifndef MSB_LONG_IDLE_MS
#define MSB_LONG_IDLE_MS 30000
#endif
