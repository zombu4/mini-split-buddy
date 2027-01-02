// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// cloudtls_engine.h - the cloud link's TLS 1.2 client on BearSSL, without anything of a platform: the pinned key, the
// engine's set-up, and the handshake, writing, reading and closing over a transport the caller gives. The ESP8266 side
// is hal/esp8266/cloudtls.cpp; the host tests drive it over sockets (test/native/test_cloudtls.cpp).
//
// The server's key is pinned with BearSSL's known-key check: the certificate's contents are not read, and only a server
// that holds the private key signs a ServerKeyExchange the client accepts. The point is taken from the DER by
// msb_cloudtls_key and not by br_pkey_decoder: the ESP8266 core's decoder returns a P-256 point without its leading
// 04 byte, with which no signature verifies.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <bearssl/bearssl_ssl.h>

#ifdef __cplusplus
extern "C" {
#endif

// The memory of one connection's TLS state, beside its two record buffers.
typedef struct {
  br_ssl_client_context sc;
} msb_cloudtls;

// The pinned key and the check over it. The engine reads them during the handshake only (renegotiation is off), so the
// caller keeps them no longer than msb_cloudtls_start and msb_cloudtls_handshake take.
typedef struct {
  br_x509_knownkey_context kk;
  unsigned char point[65];  // 04, X, Y
} msb_cloudtls_pin;

// The connection under the TLS records. ctx is the caller's and is handed to every function.
typedef struct {
  int (*read)(void *ctx, unsigned char *buf, size_t len);          // bytes read, 0 for none now, below 0 for an error
  size_t (*write)(void *ctx, const unsigned char *buf, size_t len);  // bytes taken, 0 where the connection failed
  int (*available)(void *ctx);                                      // bytes that can be read without waiting
  int (*connected)(void *ctx);                                      // 0 once the other side has closed
  void (*yield)(void *ctx);                                         // lets the network run
  uint32_t (*millis)(void *ctx);
  void (*fail)(void *ctx);  // drops the connection at once: then write takes nothing and connected is 0; may come twice
} msb_cloudtls_io;

// 1 where der (len bytes, RAM or flash) is the 91 byte SubjectPublicKeyInfo of a P-256 key with an uncompressed point;
// copies the point into pin->point.
int msb_cloudtls_key(msb_cloudtls_pin *pin, const unsigned char *der, size_t len);

// Sets the engine up over in and out for a connection to name (sent as SNI), with the key of pin and the elliptic
// curve code ec. session: where its id is not empty, the server is asked to resume it; may be NULL. 1 on success, 0
// where br_ssl_engine_last_error says why.
int msb_cloudtls_start(msb_cloudtls *t, msb_cloudtls_pin *pin, const br_ec_impl *ec, void *in, size_t inLen, void *out,
                       size_t outLen, const char *name, const br_ssl_session_parameters *session);

// Runs the handshake for at most limit milliseconds. 1 once application data can be sent. Else 0, and *error is
// BearSSL's error, 0 where it names none (the time ran out or the other side closed).
int msb_cloudtls_handshake(br_ssl_engine_context *eng, const msb_cloudtls_io *io, void *ctx, uint32_t limit,
                           int *error);
// Sends all len bytes, in as many records as they take, for at most limit milliseconds. Returns the bytes whose record
// left: len, or less where the connection failed or the time ran out; then the connection is dropped (io->fail), since
// a record still due would block every later call and a cut message would corrupt the stream.
size_t msb_cloudtls_write(br_ssl_engine_context *eng, const msb_cloudtls_io *io, void *ctx, const unsigned char *buf,
                          size_t len, uint32_t limit);
// Sends what the engine still holds, for at most limit milliseconds. 1 once it has left; else the connection is dropped.
int msb_cloudtls_flush(br_ssl_engine_context *eng, const msb_cloudtls_io *io, void *ctx, uint32_t limit);
// The three below take in what has arrived and do not wait for more.
// The bytes of application data that can be read.
size_t msb_cloudtls_available(br_ssl_engine_context *eng, const msb_cloudtls_io *io, void *ctx);
// Copies at most len of them. Their number; 0 where there is none yet; -1 where there is none and none will come.
int msb_cloudtls_read(br_ssl_engine_context *eng, const msb_cloudtls_io *io, void *ctx, unsigned char *buf,
                      size_t len);
// The first of them without taking it, -1 where there is none.
int msb_cloudtls_peek(br_ssl_engine_context *eng, const msb_cloudtls_io *io, void *ctx);
// 1 while there is data to read, or the connection is up on both layers.
int msb_cloudtls_connected(br_ssl_engine_context *eng, const msb_cloudtls_io *io, void *ctx);
// Sends close_notify and waits at most limit milliseconds for the other side's.
void msb_cloudtls_close(br_ssl_engine_context *eng, const msb_cloudtls_io *io, void *ctx, uint32_t limit);

#ifdef __cplusplus
}
#endif
