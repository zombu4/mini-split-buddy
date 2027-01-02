// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// tls.h - one TLS 1.2 connection on port 443 for the online update (online.h). The server's certificate is not
// validated: what is downloaded is authenticated by its own signature (relsig.h), and no credential or setting is
// sent. Definitions: hal/<platform>/tls.cpp.
#pragma once
#include <cstddef>
#include <cstdint>

namespace hal::tls {
// Memory. Opening a connection allocates, and the ESP8266 core restarts the dongle when an allocation of its own
// fails, so a job reserves first and looks at the room again before every open().
// Called once at boot: takes what every connection needs for the whole run, where the platform has such a thing and
// the heap has room for it (ESP8266, the second stack).
void holdStack();
const char *roomError();  // why there is no room to open a connection now, nullptr if there is
// For a job: roomError(), then what every connection of the job needs is allocated once and kept until unreserve().
const char *reserve();
void unreserve();
// For an online check: whether the main heap has room for it with this many event streams kept open; bridgeOpen says
// that a TCP bridge client is connected, whose memory is taken already. free and block: the two readings of the main
// heap it decides on.
bool streamsFit(size_t streams, bool bridgeOpen, uint32_t &free, uint32_t &block);
uint32_t stackUsed();  // most bytes of the TLS stack used since reserve(), 0 if the platform does not know
// A buffer for the caller: where the platform has a second heap (ESP8266), from it, so that the connection's room in
// the main one stays free. nullptr if there is no room; release() takes it back, and nullptr.
void *scratch(size_t size);
void release(void *block);
// TCP connection at most 10 s, handshake with SNI at most 15 s (the core's); closes an open one.
bool open(const char *host);
bool write(const uint8_t *data, size_t len);
int read(uint8_t *to, size_t n);  // the bytes read, 0 none yet, -1 closed by the server or failed
bool fatal();                     // failed in a way another try cannot mend (a record larger than the buffer)
// Readings of the job since reserve(): the TLS engine's last error on any of its connections (BearSSL's number, 0 none;
// ESP8266: as the core's getLastSSLError() gives it), and the bytes read() returned after it had seen a close.
int lastError();
uint32_t lateBytes();
void close();
}
