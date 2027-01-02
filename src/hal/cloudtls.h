// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// cloudtls.h - the one TLS 1.2 connection of the cloud link, to the server's broker or sign-up port, with the server's
// public key pinned: the certificate's contents are not read, and only a server that holds the private key completes
// the handshake. The records are 512 bytes of data at most. Definitions: hal/<platform>/cloudtls.cpp.
#pragma once
#include <cstddef>
#include <cstdint>

class Client;

namespace hal::cloudtls {
// A TLS session as the platform's library keeps it (BearSSL's br_ssl_session_parameters, 2-byte aligned), for a
// shorter handshake next time: a buffer of this size, zeroed before its first use, kept by the caller. It is written
// when a connection is ended in order.
const size_t SESSION_BYTES = 86;

// Why there is no room for a connection now, nullptr if there is. dramNeed: what the main heap has to have free.
const char *roomError(uint32_t dramNeed);
// Looks name up (at most 2 s), connects (at most 5 s) and does the handshake (at most 15 s) with the key of len bytes
// (DER SubjectPublicKeyInfo, in RAM or flash). nullptr if any of it fails; then *handshake (if given) says that the
// TCP connection opened and the TLS handshake failed, and *error (if given) is the library's number of that failure:
// 0 where it names none (the handshake ran out of time or the server closed), else the BearSSL error. Both are false
// and 0 where the server was not reached. The connection's memory is taken before the server is asked for: where it is
// refused, *error is -1000 and *handshake is false. Closes an open connection first. The client it returns does not
// connect by itself (its connect() answers 0), and stays valid until close(), abort() or the next open().
Client *open(const char *name, uint16_t port, const uint8_t *der, size_t len, uint8_t *session = nullptr,
             bool *handshake = nullptr, int *error = nullptr);
bool mflnOk();   // the server took the 512 byte fragment length
void close();    // ends the connection in order and keeps its session
void abort();    // drops it without a close_notify (the core's abort still waits up to 300 ms for data on its way) and
                 // frees everything
}
