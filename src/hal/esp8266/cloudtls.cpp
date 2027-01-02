// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// cloudtls.cpp - ESP8266 side of ../cloudtls.h: the client of ../../cloudtls_engine.h over a WiFiClient, with 512 byte
// records, the server's key pinned and the low-stack P-256 of p256_verify.c. The TLS state, the record buffers and the
// client object are in the IRAM heap; the name lookup's and the TCP connection's memory stays in the main heap. BearSSL
// runs on the second stack, which is held from boot (tls_budget.h).
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <StackThunk.h>
#include <umm_malloc/umm_heap_select.h>
#include <new>
#include "../cloudtls.h"
#include "../../cloudtls_engine.h"
#include "p256_verify.h"
#include "tls_budget.h"

// The eight calls the engine needs over the second stack are the core's thunks; it has none for the close, which runs
// the handshake code too and encrypts the close_notify.
extern "C" {
make_stack_thunk(br_ssl_engine_close);
}

namespace hal::cloudtls {
namespace {
const uint32_t LOOKUP_MS = 2000;
const uint32_t TCP_MS = 5000;  // the TCP connect's time limit, then a write's
const uint32_t HANDSHAKE_MS = 15000;
const uint32_t CLOSE_MS = 500;
const size_t IN_BYTES = tlsbudget::CLOUD_IN + tlsbudget::IN_OVERHEAD;
const size_t OUT_BYTES = tlsbudget::CLOUD_OUT + tlsbudget::OUT_OVERHEAD;

// The transport: ctx is the WiFiClient.
WiFiClient *tcpOf(void *ctx) { return static_cast<WiFiClient *>(ctx); }
// read() only after available() said there is something: the core's read() of a client without a connection faults.
int ioRead(void *ctx, unsigned char *buf, size_t len) { return tcpOf(ctx)->read(buf, len); }
size_t ioWrite(void *ctx, const unsigned char *buf, size_t len) { return tcpOf(ctx)->write(buf, len); }
int ioAvailable(void *ctx) { return tcpOf(ctx)->available(); }
int ioConnected(void *ctx) { return tcpOf(ctx)->connected(); }
void ioYield(void *) { optimistic_yield(100); }
uint32_t ioMillis(void *) { return millis(); }
// After abort() the connection's pcb is gone: write() then takes nothing at once and connected() is 0.
void ioFail(void *ctx) { tcpOf(ctx)->abort(); }
const msb_cloudtls_io IO = {ioRead, ioWrite, ioAvailable, ioConnected, ioYield, ioMillis, ioFail};

// The connection as PubSubClient and cloud.cpp use it. It holds the second stack's reference, so that the stack cannot
// be freed under it. stop() gives the TLS memory back and leaves the object, which its user still points to; only
// close() and abort() below delete it. Without TLS state every method answers that there is no connection.
struct Conn final : Client {
  WiFiClient tcp;
  msb_cloudtls *tls;
  uint8_t *in, *out;
  uint8_t *session;  // the caller's SESSION_BYTES, or nullptr

  Conn(msb_cloudtls *t, uint8_t *i, uint8_t *o, uint8_t *s) : tls(t), in(i), out(o), session(s) {
    stack_thunk_add_ref();
  }
  ~Conn() {
    release();
    stack_thunk_del_ref();
  }
  br_ssl_engine_context *eng() { return &tls->sc.eng; }
  void release() {
    delete tls;
    delete[] in;
    delete[] out;
    tls = nullptr;
    in = out = nullptr;
  }
  void drop() {
    tcp.abort();
    release();
  }

  // A connection is opened only by hal::cloudtls::open, which holds the pin.
  int connect(IPAddress, uint16_t) override { return 0; }
  int connect(const char *, uint16_t) override { return 0; }
  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t *buf, size_t size) override {
    return tls ? msb_cloudtls_write(eng(), &IO, &tcp, buf, size, TCP_MS) : 0;
  }
  int available() override { return tls ? msb_cloudtls_available(eng(), &IO, &tcp) : 0; }
  int read() override {
    uint8_t c;
    return read(&c, 1) == 1 ? c : -1;
  }
  int read(uint8_t *buf, size_t size) override { return tls ? msb_cloudtls_read(eng(), &IO, &tcp, buf, size) : -1; }
  int peek() override { return tls ? msb_cloudtls_peek(eng(), &IO, &tcp) : -1; }
  void flush() override {
    if (tls && msb_cloudtls_flush(eng(), &IO, &tcp, TCP_MS)) tcp.flush();
  }
  // Ends the connection in order and keeps its session: only a connection whose handshake completed lives to get here.
  void stop() override {
    if (tls) {
      tcp.setTimeout(CLOSE_MS);  // the close_notify's write is held to this, not to TCP_MS
      msb_cloudtls_close(eng(), &IO, &tcp, CLOSE_MS);
      if (session)
        br_ssl_engine_get_session_parameters(eng(), reinterpret_cast<br_ssl_session_parameters *>(session));
    }
    tcp.stop(CLOSE_MS);
    release();
  }
  uint8_t connected() override { return tls && msb_cloudtls_connected(eng(), &IO, &tcp); }
  operator bool() override { return connected(); }
};
Conn *conn = nullptr;
}

// tls_budget.h counts with these; a core or BearSSL that changes one has to be budgeted again. Each block is what the
// heap takes for it: a 4 byte header, rounded up to 8.
static_assert(sizeof(br_ssl_session_parameters) == SESSION_BYTES, "TLS session size: cloudtls.h");
static_assert(((sizeof(msb_cloudtls) + 4 + 7) & ~7u) == tlsbudget::CLOUD_TLS, "TLS state size: tls_budget.h");
static_assert(((IN_BYTES + 4 + 7) & ~7u) == tlsbudget::CLOUD_IN_BLOCK, "record buffer in: tls_budget.h");
static_assert(((OUT_BYTES + 4 + 7) & ~7u) == tlsbudget::CLOUD_OUT_BLOCK, "record buffer out: tls_budget.h");
static_assert(((sizeof(Conn) + 4 + 7) & ~7u) == tlsbudget::CLOUD_CONN, "client object size: tls_budget.h");

const char *roomError(uint32_t dramNeed) {
  {
    HeapSelectDram dram;
    // The second stack is never allocated for this connection: without the one held from boot there is no link.
    if (!stack_thunk_get_refcnt() || ESP.getFreeHeap() < dramNeed || ESP.getMaxFreeBlockSize() < tlsbudget::HELD_BLOCK)
      return "not enough free memory";
  }
  HeapSelectIram iram;
  if (ESP.getFreeHeap() < tlsbudget::CLOUD_HELD_IRAM || ESP.getMaxFreeBlockSize() < tlsbudget::CLOUD_TLS)
    return "not enough free memory";
  return nullptr;
}

void abort() {
  if (!conn) return;
  conn->drop();
  delete conn;
  conn = nullptr;
}

void close() {
  if (!conn) return;
  conn->stop();  // saves the session
  delete conn;
  conn = nullptr;
}

Client *open(const char *name, uint16_t port, const uint8_t *der, size_t len, uint8_t *session, bool *handshake,
             int *error) {
  close();
  if (handshake) *handshake = false;
  if (error) *error = 0;
  // Checked first, so that a key that is none costs no memory and no lookup. The pin lives on the main stack for the
  // handshake, the only time the engine reads it.
  msb_cloudtls_pin pin;
  if (!msb_cloudtls_key(&pin, der, len)) return nullptr;
  // All of the connection's memory is taken before the server is asked for, the largest block first. Only these
  // allocations are made with the second heap selected. Without the second stack held, a reference would allocate it,
  // and the core aborts where that fails.
  if (stack_thunk_get_refcnt()) {
    HeapSelectIram iram;
    msb_cloudtls *tls = new (std::nothrow) msb_cloudtls;
    uint8_t *in = tls ? new (std::nothrow) uint8_t[IN_BYTES] : nullptr;
    uint8_t *out = in ? new (std::nothrow) uint8_t[OUT_BYTES] : nullptr;
    conn = out ? new (std::nothrow) Conn(tls, in, out, session) : nullptr;
    if (!conn) {
      delete tls;
      delete[] in;
      delete[] out;
    }
  }
  if (!conn) {
    if (error) *error = -1000;
    return nullptr;
  }
  IPAddress address;
  conn->tcp.setTimeout(TCP_MS);
  if (!WiFi.hostByName(name, address, LOOKUP_MS) || !conn->tcp.connect(address, port)) {
    abort();
    return nullptr;
  }
  if (handshake) *handshake = true;
  int failure = 0;
  bool up = false;
  if (msb_cloudtls_start(conn->tls, &pin, msb_ec_low_stack(), conn->in, IN_BYTES, conn->out, OUT_BYTES, name,
                         reinterpret_cast<const br_ssl_session_parameters *>(session)))
    up = msb_cloudtls_handshake(conn->eng(), &IO, &conn->tcp, HANDSHAKE_MS, &failure);
  else
    failure = br_ssl_engine_last_error(conn->eng());
  if (up) return conn;
  if (error) *error = failure;
  abort();
  return nullptr;
}

bool mflnOk() { return conn && conn->tls && br_ssl_engine_get_mfln_negotiated(conn->eng()); }

}
