// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host stand-in for LibreTiny's WebServer library, as far as src/hal/ambz2/ uses it. The send paths follow
// ext/WebServer/WebServer.cpp:402-487: which bytes go through the two virtual writes and which go to the client itself.
#pragma once
#include <Arduino.h>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#define CONTENT_LENGTH_UNKNOWN ((size_t)-1)
#define CONTENT_LENGTH_NOT_SET ((size_t)-2)

enum HTTPMethod { HTTP_GET, HTTP_POST };
struct HTTPUpload {};
class RequestHandler;

// The connection, with what LwIPClient::write does on a slow or a broken one: a call takes at most perWrite bytes,
// takes nothing while stalls is above 0, lasts writeMs, and after goneAt bytes in total the client is gone.
struct StubClient {
  std::vector<size_t> asked;  // the length of every write call
  std::string data;           // what was taken
  size_t perWrite = SIZE_MAX, goneAt = SIZE_MAX;
  int stalls = 0, stops = 0;
  uint32_t writeMs = 0;
  bool open = true;
  size_t write(const uint8_t *b, size_t n) {
    asked.push_back(n);
    fake_ms += writeMs;
    if (!open) return 0;
    if (stalls > 0) {
      stalls--;
      return 0;
    }
    size_t take = n < perWrite ? n : perWrite;
    if (take >= goneAt - data.size()) {
      take = goneAt - data.size();
      open = false;
    }
    data.append(reinterpret_cast<const char *>(b), take);
    return take;
  }
  size_t write(const char *b, size_t n) { return write(reinterpret_cast<const uint8_t *>(b), n); }
  uint8_t connected() { return open; }
  void stop() {
    open = false;
    stops++;
  }
};

class WebServer {
 public:
  std::vector<RequestHandler *> handlers;
  std::function<void()> request;  // what the next handleClient() runs, as a route's handler
  WebServer(int = 80) {}
  virtual ~WebServer() {}
  virtual void handleClient() {
    if (request) request();
  }
  void addHandler(RequestHandler *h) { handlers.push_back(h); }
  void collectHeaders(const char **, size_t) {}
  StubClient &client() { return _currentClient; }
  void setContentLength(size_t n) { _contentLength = n; }
  void send(int code, const char *type, const String &content = String()) {
    const std::string header = prepare(code, type, content.length());
    _currentClientWrite(header.c_str(), header.size());
    if (content.length()) sendContent(content);
  }
  void send_P(int code, PGM_P type, PGM_P content, size_t length) {
    sendContent(String(prepare(code, type, length).c_str()));
    sendContent_P(content, length);
  }
  void sendContent(const String &content) { sendContent(content.c_str(), content.length()); }
  void sendContent(const char *content, size_t length) {
    if (_chunked) {
      char size[11];
      snprintf(size, sizeof(size), "%x\r\n", static_cast<unsigned>(length));
      _currentClientWrite(size, strlen(size));
    }
    _currentClientWrite(content, length);
    if (_chunked) {
      _currentClient.write("\r\n", 2);
      if (!length) _chunked = false;
    }
  }
  void sendContent_P(PGM_P content, size_t length) { _currentClientWrite_P(content, length); }

 protected:
  virtual size_t _currentClientWrite(const char *b, size_t l) { return _currentClient.write(b, l); }
  virtual size_t _currentClientWrite_P(PGM_P b, size_t l) { return _currentClient.write(b, l); }
  StubClient _currentClient;
  bool _chunked = false;
  size_t _contentLength = CONTENT_LENGTH_NOT_SET;

 private:
  std::string prepare(int code, const char *type, size_t length) {
    if (_contentLength != CONTENT_LENGTH_NOT_SET) length = _contentLength;
    _contentLength = CONTENT_LENGTH_NOT_SET;
    std::string h = "HTTP/1.1 " + std::to_string(code) + "\r\nContent-Type: " + type + "\r\n";
    if (length == CONTENT_LENGTH_UNKNOWN) {
      _chunked = true;
      h += "Transfer-Encoding: chunked\r\n";
    } else {
      h += "Content-Length: " + std::to_string(length) + "\r\n";
    }
    return h + "\r\n";
  }
};
