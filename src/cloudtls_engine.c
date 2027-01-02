// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// cloudtls_engine.c - see cloudtls_engine.h.
#include <string.h>
#ifdef ARDUINO
#include <pgmspace.h>
#else
#define memcpy_P memcpy
#endif
#include "cloudtls_engine.h"

// On the ESP8266 the calls that run BearSSL's record and handshake code go over the second stack, through the core's
// thunks (BearSSLHelpers.cpp) and one of hal/esp8266/cloudtls.cpp for the close, which the core has none for.
#ifdef ARDUINO_ARCH_ESP8266
#define ON_STACK(f) thunk_##f
unsigned char *thunk_br_ssl_engine_sendapp_buf(const br_ssl_engine_context *cc, size_t *len);
void thunk_br_ssl_engine_sendapp_ack(br_ssl_engine_context *cc, size_t len);
unsigned char *thunk_br_ssl_engine_recvapp_buf(const br_ssl_engine_context *cc, size_t *len);
void thunk_br_ssl_engine_recvapp_ack(br_ssl_engine_context *cc, size_t len);
unsigned char *thunk_br_ssl_engine_sendrec_buf(const br_ssl_engine_context *cc, size_t *len);
void thunk_br_ssl_engine_sendrec_ack(br_ssl_engine_context *cc, size_t len);
unsigned char *thunk_br_ssl_engine_recvrec_buf(const br_ssl_engine_context *cc, size_t *len);
void thunk_br_ssl_engine_recvrec_ack(br_ssl_engine_context *cc, size_t len);
void thunk_br_ssl_engine_close(br_ssl_engine_context *cc);
#else
#define ON_STACK(f) f
#endif

int msb_cloudtls_key(msb_cloudtls_pin *pin, const unsigned char *der, size_t len) {
  // SubjectPublicKeyInfo of an EC key on secp256r1, up to the point's first byte (04, uncompressed).
  const unsigned char head[27] = {0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02, 0x01, 0x06,
                                  0x08, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x03, 0x01, 0x07, 0x03, 0x42, 0x00, 0x04};
  unsigned char copy[91];
  if (len != sizeof(copy)) return 0;
  memcpy_P(copy, der, sizeof(copy));  // the public server's keys are in flash
  if (memcmp(copy, head, sizeof(head))) return 0;
  memcpy(pin->point, copy + sizeof(copy) - sizeof(pin->point), sizeof(pin->point));
  return 1;
}

int msb_cloudtls_start(msb_cloudtls *t, msb_cloudtls_pin *pin, const br_ec_impl *ec, void *in, size_t inLen, void *out,
                       size_t outLen, const char *name, const br_ssl_session_parameters *session) {
  // Both suites are ECDHE with an ECDSA server key, which is what a pinned P-256 key can serve; SHA-256 is all they
  // and the signature need, so it is also the only hash the client offers to have signatures made with.
  const uint16_t suites[2] = {BR_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,
                              BR_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256};
  br_ssl_engine_context *eng = &t->sc.eng;
  br_ec_public_key key;
  int resume = 0;

  br_ssl_client_zero(&t->sc);
  br_ssl_engine_add_flags(eng, BR_OPT_NO_RENEGOTIATION);
  br_ssl_engine_set_versions(eng, BR_TLS12, BR_TLS12);
  br_ssl_engine_set_suites(eng, suites, sizeof(suites) / sizeof(suites[0]));
  br_ssl_engine_set_hash(eng, br_sha256_ID, &br_sha256_vtable);
  br_ssl_engine_set_prf_sha256(eng, &br_tls12_sha256_prf);
  br_ssl_engine_set_ec(eng, ec);
  br_ssl_engine_set_ecdsa(eng, br_ecdsa_i15_vrfy_asn1);  // the ESP8266's library holds no i31 code
  br_ssl_engine_set_default_chapol(eng);
  br_ssl_engine_set_default_aes_gcm(eng);

  key.curve = BR_EC_secp256r1;
  key.q = pin->point;
  key.qlen = sizeof(pin->point);
  br_x509_knownkey_init_ec(&pin->kk, &key, BR_KEYTYPE_SIGN);  // copies key; the point stays where it is
  br_ssl_engine_set_x509(eng, &pin->kk.vtable);
  br_ssl_engine_set_buffers_bidi(eng, in, inLen, out, outLen);

  if (session && session->session_id_len) {
    br_ssl_engine_set_session_parameters(eng, session);
    resume = 1;  // without it br_ssl_client_reset forgets the session
  }
  return br_ssl_client_reset(&t->sc, name, resume);
}

// Moves records between the engine and the transport until the engine is in one of the states of target.
// Returns 1 then; 0 where wait is 0 and nothing more can be done now; -1 where the engine has closed, the transport has
// failed or closed with a record still due, or (wait) limit milliseconds have passed since start.
static int pump(br_ssl_engine_context *eng, const msb_cloudtls_io *io, void *ctx, unsigned target, int wait,
                uint32_t start, uint32_t limit) {
  for (;;) {
    unsigned state;
    unsigned char *buf;
    size_t len;

    if (wait && (uint32_t)(io->millis(ctx) - start) >= limit) return -1;
    io->yield(ctx);  // each round, waiting or not: a run of records with no application data must not starve the rest
    state = br_ssl_engine_current_state(eng);
    if (state & BR_SSL_CLOSED) return -1;
    if (state & BR_SSL_SENDREC) {  // what is due out goes first
      size_t sent;
      buf = ON_STACK(br_ssl_engine_sendrec_buf)(eng, &len);
      sent = io->write(ctx, buf, len);
      if (!sent) {
        io->fail(ctx);  // the record stays due: without this every later call would try to send it again
        return -1;
      }
      ON_STACK(br_ssl_engine_sendrec_ack)(eng, sent);
      continue;
    }
    if (state & target) return 1;
    if (state & BR_SSL_RECVREC) {
      if (io->available(ctx) > 0) {
        int got;
        buf = ON_STACK(br_ssl_engine_recvrec_buf)(eng, &len);
        got = io->read(ctx, buf, len);
        if (got < 0) return -1;
        if (got > 0) {
          ON_STACK(br_ssl_engine_recvrec_ack)(eng, (size_t)got);
          continue;
        }
      } else if (!io->connected(ctx) && io->available(ctx) <= 0) {  // asked again: data may have come with the close
        return -1;
      }
    }
    if (!wait) return 0;
  }
}

int msb_cloudtls_handshake(br_ssl_engine_context *eng, const msb_cloudtls_io *io, void *ctx, uint32_t limit,
                           int *error) {
  if (pump(eng, io, ctx, BR_SSL_SENDAPP, 1, io->millis(ctx), limit) == 1) return 1;
  *error = br_ssl_engine_last_error(eng);
  return 0;
}

size_t msb_cloudtls_write(br_ssl_engine_context *eng, const msb_cloudtls_io *io, void *ctx, const unsigned char *buf,
                          size_t len, uint32_t limit) {
  const uint32_t start = io->millis(ctx);
  size_t done = 0;
  while (done < len) {
    unsigned char *to;
    size_t room;
    if (pump(eng, io, ctx, BR_SSL_SENDAPP, 1, start, limit) != 1) break;
    to = ON_STACK(br_ssl_engine_sendapp_buf)(eng, &room);
    if (room > len - done) room = len - done;
    memcpy(to, buf + done, room);
    ON_STACK(br_ssl_engine_sendapp_ack)(eng, room);
    br_ssl_engine_flush(eng, 0);
    if (pump(eng, io, ctx, BR_SSL_SENDAPP, 1, start, limit) != 1) break;  // until the record has left
    done += room;
  }
  if (done < len) io->fail(ctx);
  return done;
}

int msb_cloudtls_flush(br_ssl_engine_context *eng, const msb_cloudtls_io *io, void *ctx, uint32_t limit) {
  br_ssl_engine_flush(eng, 0);
  if (pump(eng, io, ctx, BR_SSL_SENDAPP, 1, io->millis(ctx), limit) == 1) return 1;
  io->fail(ctx);
  return 0;
}

// The application data the engine holds, after what has arrived is taken in. NULL where there is none.
static const unsigned char *received(br_ssl_engine_context *eng, const msb_cloudtls_io *io, void *ctx, size_t *len) {
  const unsigned char *data;
  io->yield(ctx);  // a caller that polls in a loop would else never let the network deliver
  pump(eng, io, ctx, BR_SSL_RECVAPP, 0, 0, 0);
  data = ON_STACK(br_ssl_engine_recvapp_buf)(eng, len);
  if (!data) *len = 0;
  return data;
}

size_t msb_cloudtls_available(br_ssl_engine_context *eng, const msb_cloudtls_io *io, void *ctx) {
  size_t len;
  received(eng, io, ctx, &len);
  return len;
}

int msb_cloudtls_read(br_ssl_engine_context *eng, const msb_cloudtls_io *io, void *ctx, unsigned char *buf,
                      size_t len) {
  size_t held;
  const unsigned char *data = received(eng, io, ctx, &held);
  if (!held) return (br_ssl_engine_current_state(eng) & BR_SSL_CLOSED) || !io->connected(ctx) ? -1 : 0;
  if (held > len) held = len;
  if (!held) return 0;
  memcpy(buf, data, held);
  ON_STACK(br_ssl_engine_recvapp_ack)(eng, held);
  return (int)held;
}

int msb_cloudtls_peek(br_ssl_engine_context *eng, const msb_cloudtls_io *io, void *ctx) {
  size_t len;
  const unsigned char *data = received(eng, io, ctx, &len);
  return len ? data[0] : -1;
}

int msb_cloudtls_connected(br_ssl_engine_context *eng, const msb_cloudtls_io *io, void *ctx) {
  if (msb_cloudtls_available(eng, io, ctx)) return 1;
  return !(br_ssl_engine_current_state(eng) & BR_SSL_CLOSED) && io->connected(ctx);
}

void msb_cloudtls_close(br_ssl_engine_context *eng, const msb_cloudtls_io *io, void *ctx, uint32_t limit) {
  ON_STACK(br_ssl_engine_close)(eng);
  pump(eng, io, ctx, 0, 1, io->millis(ctx), limit);  // no state is asked for: it ends when the engine has closed
}
