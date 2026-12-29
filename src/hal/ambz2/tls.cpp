// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// tls.cpp - AmebaZ2 side of ../tls.h: bearclient.h over LibreTiny's WiFiClient. The input buffer holds a whole TLS
// record (16 KB) when the heap has room for it, else 4 KB with the record overhead, which the servers have to keep to
// (the download asks for small ranges, online.cpp).
#include <Arduino.h>
#include <libretiny.h>
#include <WiFi.h>
#include <new>
#include <stdlib.h>
#include "../tls.h"
#include "../rng.h"
#include "bearclient.h"

namespace hal::tls {
namespace {
const size_t LARGE_IN = 16384 + 325, SMALL_IN = 4096 + 325, OUT = 512 + 85;

struct Clock {
  uint32_t now() { return millis(); }
  void pause() {
    lt_wdt_feed();
    delay(1);
  }
};

struct Connection {
  WiFiClient socket;
  msbtls::Client tls;
  uint8_t out[OUT];
  uint8_t *in = nullptr;
  ~Connection() {
    socket.stop();
    delete[] in;
  }
};

Connection *connection = nullptr;
bool tooLarge = false;
int sslError = 0;   // of this job's connections: the engine's last error, 0 none
uint32_t late = 0;  // and the bytes read after a close was seen

void noteError() {
  if (const int error = br_ssl_engine_last_error(&connection->tls.ssl.eng)) sslError = error;
}
}

void holdStack() {}  // no second stack on this platform

const char *roomError() {
  return lt_heap_get_free() < sizeof(Connection) + SMALL_IN + 4096 ? "not enough free memory" : nullptr;
}

// Nothing is kept between connections here, and no allocation of this file restarts the dongle when it fails.
const char *reserve() {
  if (const char *why = roomError()) return why;
  sslError = 0;
  late = 0;
  return nullptr;
}
void unreserve() {}
uint32_t stackUsed() { return 0; }

void *scratch(size_t size) { return malloc(size); }
void release(void *block) { free(block); }

void close() {
  delete connection;
  connection = nullptr;
}

bool open(const char *host) {
  close();
  tooLarge = false;
  // Zeroed: a connection that fails before the engine is set up reads as without an error.
  connection = new (std::nothrow) Connection();
  if (!connection) return false;
  size_t inLen = LARGE_IN;
  if (lt_heap_get_free() > LARGE_IN + 32768) connection->in = new (std::nothrow) uint8_t[LARGE_IN];
  if (!connection->in) {
    inLen = SMALL_IN;
    connection->in = new (std::nothrow) uint8_t[SMALL_IN];
  }
  uint32_t seed[8];
  for (uint32_t &word : seed) word = hal::rng::next();
  Clock clock;
  lt_wdt_feed();
  if (connection->in && connection->socket.connect(host, 443, 10000) == 1 &&
      connection->tls.start(host, connection->in, inLen, connection->out, OUT, reinterpret_cast<uint8_t *>(seed),
                            sizeof(seed)) &&
      connection->tls.handshake(connection->socket, clock, 10000))
    return true;
  if (connection->in) {
    tooLarge = connection->tls.tooLarge();
    noteError();
  }
  close();
  return false;
}

bool write(const uint8_t *data, size_t len) {
  return connection && connection->tls.write(connection->socket, data, len);
}

int read(uint8_t *to, size_t n) {
  if (!connection) return -1;
  const int got = connection->tls.read(connection->socket, to, n);
  if (got < 0 && connection->tls.tooLarge()) tooLarge = true;
  if (got > 0 && connection->tls.closeSeen) late += got;
  if (got <= 0) noteError();
  return got;
}

bool fatal() { return tooLarge; }
int lastError() { return sslError; }
uint32_t lateBytes() { return late; }
}
