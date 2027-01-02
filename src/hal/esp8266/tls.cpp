// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// tls.cpp - ESP8266 side of ../tls.h: the core's WiFiClientSecure (BearSSL) with a 4096 byte input and a 512 byte
// output buffer, TLS 1.2 only, no certificate validation. The connection's memory is taken from the IRAM heap, all but
// the second stack and what lwIP allocates, which the core keeps in DRAM (tls_budget.h).
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <WiFiClientSecure.h>
#include <ESP8266WebServer.h>
#include <StackThunk.h>
#include <umm_malloc/umm_heap_select.h>
#include <new>
#include "../tls.h"
#include <lwip/priv/tcp_priv.h>
#include <include/ClientContext.h>
#include "../../acaux.h"
#include "../../config.h"
#include "inner_client.h"
#include "p256_verify.h"
#include "stack_hold.h"
#include "tls_budget.h"
#include "tls_read.h"

#ifndef MMU_IRAM_HEAP
#error "the online update needs the IRAM heap: -DPIO_FRAMEWORK_ARDUINO_MMU_CACHE16_IRAM48_SECHEAP_SHARED"
#endif

// The core's client sets its EC code with this call (WiFiClientSecureBearSSL.cpp, br_ssl_client_base_init), which the
// linker sends here (-Wl,--wrap, platformio.ini): the P-256 signature check of the server's key exchange then takes
// less of the second stack (p256_verify.c).
extern "C" void __real_br_ssl_engine_set_default_ecdsa(br_ssl_engine_context *eng);
extern "C" void __wrap_br_ssl_engine_set_default_ecdsa(br_ssl_engine_context *eng) {
  __real_br_ssl_engine_set_default_ecdsa(eng);
  br_ssl_engine_set_ec(eng, msb_ec_low_stack());
}

namespace hal::tls {
namespace {
InnerClient *client = nullptr;
bool tooLarge = false;
bool reserved = false;  // this file holds a reference to the second stack
bool closeSeen = false;  // of the open connection (tls_read.h)
int sslError = 0;        // of this job's connections: the engine's last error, 0 none
uint32_t late = 0;       // and the bytes read after a close was seen

void noteError() {
  if (const int error = client->getLastSSLError()) sslError = error;
}
}

// tls_budget.h counts with these; a core or BearSSL that changes one has to be budgeted again.
static_assert(sizeof(br_ssl_client_context) == tlsbudget::CLIENT_CONTEXT, "client context size: tls_budget.h");
static_assert(sizeof(br_x509_decoder_context) == tlsbudget::DECODER, "certificate decoder size: tls_budget.h");
static_assert(sizeof(br_sha256_context) == tlsbudget::SHA256, "SHA-256 context size: tls_budget.h");
static_assert(sizeof(br_sha1_context) == tlsbudget::SHA1, "SHA-1 context size: tls_budget.h");
static_assert(AUX_LOG_ENTRIES * sizeof(AuxLogEntry) + 8 == tlsbudget::LOG_BLOCK, "frame log size: tls_budget.h");
static_assert(sizeof(Config) == tlsbudget::CONFIG_BYTES, "settings record size: tls_budget.h");
static_assert(TCP_WND == tlsbudget::WEB_WINDOW, "receive window: tls_budget.h");
static_assert(sizeof(tcp_pcb) + 8 <= tlsbudget::TCP_BLOCK, "TCP control block size: tls_budget.h");
static_assert(sizeof(HTTPUpload) + 3 * 64 <= tlsbudget::UPLOAD_OBJECT, "upload object size: tls_budget.h");

void holdStack() { tlsbudget::holdStackAtBoot(); }

const char *roomError() {
  {
    HeapSelectDram dram;
    // A held stack is not allocated again; a further connection of a reserved job asks for less than a first look.
    if (!tlsbudget::dramFits(ESP.getFreeHeap(), ESP.getMaxFreeBlockSize(), reserved, stack_thunk_get_refcnt() != 0))
      return "not enough free memory";
  }
  HeapSelectIram iram;
  if (!tlsbudget::iramFits(ESP.getFreeHeap(), ESP.getMaxFreeBlockSize())) return "not enough free memory";
  return nullptr;
}

bool streamsFit(size_t streams, bool bridgeOpen, uint32_t &free, uint32_t &block) {
  HeapSelectDram dram;
  free = ESP.getFreeHeap();
  block = ESP.getMaxFreeBlockSize();
  return tlsbudget::streamsFit(free, block, streams, bridgeOpen);
}

const char *reserve() {
  if (reserved) return nullptr;
  if (const char *why = roomError()) return why;
  stack_thunk_add_ref();  // in the main heap (StackThunk.cpp); it cannot fail after the look above
  stack_thunk_repaint();  // stackUsed() is this job's own reading, though the stack is held from boot
  reserved = true;
  sslError = 0;
  late = 0;
  return nullptr;
}

void unreserve() {
  if (!reserved) return;
  stack_thunk_del_ref();
  reserved = false;
}

uint32_t stackUsed() { return reserved ? stack_thunk_get_max_usage() : 0; }

void *scratch(size_t size) {
  {
    HeapSelectIram iram;
    if (void *block = malloc(size)) return block;
  }
  HeapSelectDram dram;
  return malloc(size);
}

void release(void *block) { free(block); }  // free() finds the heap a block is from

void close() {
  if (!client) return;
  client->stop();
  delete client;
  client = nullptr;
}

bool open(const char *host) {
  close();
  tooLarge = false;
  closeSeen = false;
  // The name is looked up first, so that the longest wait of it is not spent with the IRAM heap selected: what other
  // code allocates then comes from that heap (tls_budget.h, OTHERS). connect() finds the answer cached.
  IPAddress address;
  if (!WiFi.hostByName(host, address)) return false;
  // Held over the handshake: the core allocates the buffers and contexts inside connect().
  HeapSelectIram iram;
  client = new (std::nothrow) InnerClient;
  if (!client) return false;
  client->setInsecure();
  client->setSSLVersion(BR_TLS12, BR_TLS12);
  client->setBufferSizes(tlsbudget::IN, tlsbudget::OUT);
  client->setTimeout(10000);
  client->innerTimeout(10000);  // the TCP connect: the outer object's time does not reach it
  if (client->connect(host, 443)) return true;
  tooLarge = client->getLastSSLError() == BR_ERR_TOO_LARGE;
  noteError();
  close();
  return false;
}

bool write(const uint8_t *data, size_t len) { return client && client->write(data, len) == len; }

int read(uint8_t *to, size_t n) {
  if (!client) return -1;
  const int got = tlsread::read(*client, to, n, closeSeen, late);
  if (got <= 0) {
    if (client->getLastSSLError() == BR_ERR_TOO_LARGE) tooLarge = true;
    noteError();
  }
  return got;
}

bool fatal() { return tooLarge; }
int lastError() { return sslError; }
uint32_t lateBytes() { return late; }
}
