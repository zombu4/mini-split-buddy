// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// paced_server.h - LibreTiny's WebServer with every reply written in waiting pieces.
//
// LibreTiny hands a whole header or body to one LwIPClient::write (WebServer.cpp:402-487), which passes it to one
// non-blocking lwip_send. lwIP 2.1.3 (library-lwip, src/api/api_msg.c) queues it with a single tcp_write of as much of
// the length as the send buffer takes (api_msg.c:1688-1700); when its heap cannot hold that, nothing is written and the
// call ends in ERR_WOULDBLOCK (:1774-1778). LwIPClient tries 10 times (LwIPClient.cpp:191-231). lwIP marks the socket
// not writable after such a write (api_msg.c:1732-1737) and writable again once the send buffer and queue have room
// (:377-383), which says nothing about the heap, so every try can fail.
// Measured on the remote RTL8720CF dongle with image-1 (2026-12-28): bodies of 928, 1388 and 1482 bytes arrived,
// bodies of 5913, 6838 and 9661 bytes got their headers and then no byte.
//
// So the header, send, send_P, sendContent and the chunk framing all go out in pieces of at most PIECE bytes. After a
// write that took less than asked, the server waits WAIT_MS and continues where it stopped. It gives a reply up only
// when the client is gone or DEADLINE_MS after the reply's first byte, and then closes the connection, so that the
// client sees a broken reply and nothing is added behind the gap. The event stream of apiv1.cpp writes to its client
// itself and keeps its own rest.
#pragma once
#include <Arduino.h>
#include <WebServer.h>
#include <libretiny.h>

namespace hal::http {
class PacedServer : public ::WebServer {
 public:
  static const size_t PIECE = 1024;  // below the smallest failing size and the 1460-byte segment (lwipopts.h TCP_MSS)
  static const uint32_t WAIT_MS = 20;
  static const uint32_t DEADLINE_MS = 30000;  // below the loop-stall limit of diag.cpp
  using ::WebServer::WebServer;

  // One call takes at most one request, so the deadline counts per reply.
  void handleClient() override {
    timing_ = false;
    ::WebServer::handleClient();
  }

  // The library's sendContent writes the CR LF behind a chunk straight to the client (WebServer.cpp:459-466); these
  // two, which the shared code calls, send the whole chunk in waiting pieces.
  void sendContent(const ::String &content) { sendContent(content.c_str(), content.length()); }
  void sendContent(const char *content, size_t length) {
    if (!_chunked) {
      _currentClientWrite(content, length);
      return;
    }
    char size[12];
    snprintf(size, sizeof(size), "%x\r\n", static_cast<unsigned>(length));
    _currentClientWrite(size, strlen(size));
    _currentClientWrite(content, length);
    _currentClientWrite("\r\n", 2);
    if (!length) _chunked = false;
  }

 protected:
  size_t _currentClientWrite(const char *b, size_t l) override {
    return paced(reinterpret_cast<const uint8_t *>(b), l);
  }
  size_t _currentClientWrite_P(PGM_P b, size_t l) override {  // flash is in the address space on this chip
    return paced(reinterpret_cast<const uint8_t *>(b), l);
  }

 private:
  size_t paced(const uint8_t *data, size_t len) {
    if (!timing_) {
      timing_ = true;
      since_ = millis();
    }
    size_t at = 0;
    while (at < len && _currentClient.connected()) {
      const size_t n = len - at < PIECE ? len - at : PIECE;
      const size_t sent = _currentClient.write(data + at, n);
      at += sent;
      lt_wdt_feed();
      if (at == len || millis() - since_ >= DEADLINE_MS) break;
      if (sent < n) delay(WAIT_MS);  // lets the network task take acknowledgements and free its heap
    }
    if (at < len) _currentClient.stop();
    return at;
  }

  uint32_t since_ = 0;
  bool timing_ = false;
};
}
