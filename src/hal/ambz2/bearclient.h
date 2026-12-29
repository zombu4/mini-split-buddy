// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// bearclient.h - a TLS 1.2 client of BearSSL over a connected socket, without certificate validation: ECDHE with RSA
// or ECDSA and AES-GCM. Sock has write(const uint8_t *, size_t), available(), read(uint8_t *, size_t) and
// connected(); Clock has now() in milliseconds and pause(). Host-testable.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#if __has_include(<bearssl/bearssl.h>)
#include <bearssl/bearssl.h>
#else
#include <bearssl.h>
#endif

namespace msbtls {
// An X.509 engine that only takes the key of the server's certificate (BearSSL, br_x509_class).
struct KeyOnly {
  const br_x509_class *vtable;
  br_x509_decoder_context decoder;
  int certificates;
};

inline KeyOnly *keyOnlyOf(const br_x509_class **c) { return reinterpret_cast<KeyOnly *>(c); }
inline void keyStartChain(const br_x509_class **c, const char *) { keyOnlyOf(c)->certificates = 0; }
inline void keyStartCert(const br_x509_class **c, uint32_t) {
  if (!keyOnlyOf(c)->certificates) br_x509_decoder_init(&keyOnlyOf(c)->decoder, nullptr, nullptr);
}
inline void keyAppend(const br_x509_class **c, const unsigned char *data, size_t len) {
  if (!keyOnlyOf(c)->certificates) br_x509_decoder_push(&keyOnlyOf(c)->decoder, data, len);
}
inline void keyEndCert(const br_x509_class **c) { keyOnlyOf(c)->certificates++; }
inline unsigned keyEndChain(const br_x509_class **c) {
  return br_x509_decoder_get_pkey(&keyOnlyOf(c)->decoder) ? 0 : BR_ERR_X509_EMPTY_CHAIN;
}
inline const br_x509_pkey *keyGet(const br_x509_class *const *c, unsigned *usages) {
  if (usages) *usages = BR_KEYTYPE_KEYX | BR_KEYTYPE_SIGN;
  KeyOnly *k = reinterpret_cast<KeyOnly *>(const_cast<br_x509_class **>(c));
  return br_x509_decoder_get_pkey(&k->decoder);
}
inline const br_x509_class *keyOnlyClass() {
  static const br_x509_class vtable = {sizeof(KeyOnly), keyStartChain, keyStartCert, keyAppend,
                                       keyEndCert,      keyEndChain,   keyGet};
  return &vtable;
}

struct Client {
  br_ssl_client_context ssl;
  KeyOnly x509;
  bool closeSeen;  // read() found the socket closed

  // in and out are the record buffers; seed is mixed into the engine's random generator.
  bool start(const char *host, uint8_t *in, size_t inLen, uint8_t *out, size_t outLen, const uint8_t *seed,
             size_t seedLen) {
    static const uint16_t SUITES[] = {
        BR_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256, BR_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
        BR_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384, BR_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384};
    closeSeen = false;
    br_ssl_client_zero(&ssl);
    br_ssl_engine_set_versions(&ssl.eng, BR_TLS12, BR_TLS12);
    br_ssl_engine_set_suites(&ssl.eng, SUITES, sizeof(SUITES) / sizeof(SUITES[0]));
    br_ssl_client_set_default_rsapub(&ssl);
    br_ssl_engine_set_default_rsavrfy(&ssl.eng);
    br_ssl_engine_set_ec(&ssl.eng, &br_ec_all_m15);
    br_ssl_engine_set_ecdsa(&ssl.eng, br_ecdsa_i15_vrfy_asn1);
    br_ssl_engine_set_hash(&ssl.eng, br_sha256_ID, &br_sha256_vtable);
    br_ssl_engine_set_hash(&ssl.eng, br_sha384_ID, &br_sha384_vtable);
    br_ssl_engine_set_prf_sha256(&ssl.eng, &br_tls12_sha256_prf);
    br_ssl_engine_set_prf_sha384(&ssl.eng, &br_tls12_sha384_prf);
    br_ssl_engine_set_default_aes_gcm(&ssl.eng);
    x509.vtable = keyOnlyClass();
    br_ssl_engine_set_x509(&ssl.eng, &x509.vtable);
    br_ssl_engine_set_buffers_bidi(&ssl.eng, in, inLen, out, outLen);
    br_ssl_engine_inject_entropy(&ssl.eng, seed, seedLen);
    return br_ssl_client_reset(&ssl, host, 0) == 1;
  }

  // Moves records between the engine and the socket as far as both can go now. False once the connection is over.
  template <class Sock> bool pump(Sock &sock) {
    for (;;) {
      const unsigned state = br_ssl_engine_current_state(&ssl.eng);
      if (state == BR_SSL_CLOSED) return false;
      if (state & BR_SSL_SENDREC) {
        size_t n = 0;
        unsigned char *from = br_ssl_engine_sendrec_buf(&ssl.eng, &n);
        const size_t sent = sock.write(from, n);
        if (!sent) return false;
        br_ssl_engine_sendrec_ack(&ssl.eng, sent);
        continue;
      }
      if ((state & BR_SSL_RECVREC) && sock.available() > 0) {
        size_t n = 0;
        unsigned char *to = br_ssl_engine_recvrec_buf(&ssl.eng, &n);
        const size_t have = sock.available();
        const int got = sock.read(to, have < n ? have : n);
        if (got <= 0) return false;
        br_ssl_engine_recvrec_ack(&ssl.eng, got);
        continue;
      }
      return true;
    }
  }

  // Runs the handshake, at most limit milliseconds.
  template <class Sock, class Clock> bool handshake(Sock &sock, Clock &clock, uint32_t limit) {
    const uint32_t from = clock.now();
    while (clock.now() - from < limit) {
      if (!pump(sock)) return false;
      if (br_ssl_engine_current_state(&ssl.eng) & BR_SSL_SENDAPP) return true;
      if (!sock.connected() && sock.available() <= 0) return false;
      clock.pause();
    }
    return false;
  }

  template <class Sock> bool write(Sock &sock, const uint8_t *data, size_t len) {
    while (len) {
      if (!pump(sock)) return false;
      size_t room = 0;
      unsigned char *to = br_ssl_engine_sendapp_buf(&ssl.eng, &room);
      if (!to || !room) return false;
      const size_t n = len < room ? len : room;
      memcpy(to, data, n);
      br_ssl_engine_sendapp_ack(&ssl.eng, n);
      br_ssl_engine_flush(&ssl.eng, 0);
      data += n;
      len -= n;
    }
    return pump(sock);
  }

  // The bytes read, 0 none yet, -1 the connection is over and nothing is left.
  template <class Sock> int read(Sock &sock, uint8_t *to, size_t n) {
    const bool open = pump(sock);
    if (const int got = take(to, n)) return got;
    if (!open) return -1;
    if (sock.connected() || sock.available() > 0) return 0;
    closeSeen = true;
    // Bytes that arrived with the close are still unread. LibreTiny's available() answers 0 once connected() has seen
    // the close (LwIPClient.cpp), its read() still hands them out.
    while (br_ssl_engine_current_state(&ssl.eng) & BR_SSL_RECVREC) {
      size_t room = 0;
      unsigned char *into = br_ssl_engine_recvrec_buf(&ssl.eng, &room);
      const int got = sock.read(into, room);
      if (got <= 0) break;
      br_ssl_engine_recvrec_ack(&ssl.eng, got);
      if (const int have = take(to, n)) return have;
    }
    return -1;
  }

  // Decrypted bytes the engine holds, at most n of them; 0 none.
  int take(uint8_t *to, size_t n) {
    size_t have = 0;
    unsigned char *from = br_ssl_engine_recvapp_buf(&ssl.eng, &have);
    if (!from || !have) return 0;
    if (have > n) have = n;
    memcpy(to, from, have);
    br_ssl_engine_recvapp_ack(&ssl.eng, have);
    return static_cast<int>(have);
  }

  bool tooLarge() { return br_ssl_engine_last_error(&ssl.eng) == BR_ERR_TOO_LARGE; }
};
}
