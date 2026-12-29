// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ESP8266WebServer.h stub for the host-side tests of transition/main.cpp: the routes it registers and the calls its
// handlers make (libraries/ESP8266WebServer/src/ESP8266WebServer.h). The test fills the request and reads the answer.
#pragma once
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <functional>
#include <map>
#include <string>

enum HTTPMethod { HTTP_GET, HTTP_POST };
enum HTTPAuthMethod { BASIC_AUTH, DIGEST_AUTH };
enum HTTPUploadStatus { UPLOAD_FILE_START, UPLOAD_FILE_WRITE, UPLOAD_FILE_END, UPLOAD_FILE_ABORTED };

struct HTTPUpload {
  HTTPUploadStatus status;
  uint32_t contentLength;
  size_t currentSize;
  uint8_t buf[2048];
};

inline void delay(unsigned long) {}

#define CONTENT_LENGTH_UNKNOWN ((size_t)-1)

class ESP8266WebServer {
 public:
  typedef std::function<void()> Handler;
  struct Route { Handler handler, upload; };
  enum ClientFuture { CLIENT_REQUEST_CAN_CONTINUE };
  typedef void *ContentTypeFunction;
  static inline ESP8266WebServer *last = nullptr;
  explicit ESP8266WebServer(int) { last = this; }

  // the request, set by the test
  HTTPMethod requestMethod = HTTP_GET;
  std::map<std::string, std::string> headers;
  // Also callable: args() is their number.
  struct Args : std::map<std::string, std::string> {
    int operator()() const { return static_cast<int>(size()); }
  } args;
  bool loginOk = true;
  HTTPUpload up{};
  // the answer
  int status = 0;
  std::string body, location;

  WiFiClient connection;  // the request's, for client()
  std::map<std::pair<std::string, int>, Route> routes;
  Handler notFound;
  void collectHeaders(const char *, const char *) {}
  template <class F> void addHook(F) {}
  WiFiClient client() { return connection; }
  String argName(int i) const { return String(std::next(args.begin(), i)->first.c_str()); }
  bool hasArg(const char *name) const { return args.count(name); }
  void setContentLength(size_t n) { sent += "length " + std::to_string(n) + "\n"; }
  void sendContent(const String &text) { body += text.s; sent += "chunk " + std::to_string(text.s.size()) + "\n"; }
  std::string sent;  // the headers and chunks, in order
  void on(const char *path, HTTPMethod m, Handler h) { routes[{path, m}] = {h, nullptr}; }
  void on(const char *path, HTTPMethod m, Handler h, Handler u) { routes[{path, m}] = {h, u}; }
  void onNotFound(Handler h) { notFound = h; }
  void begin() {}
  void handleClient() {}
  HTTPMethod method() { return requestMethod; }
  String header(const char *name) { return String(headers[name].c_str()); }
  String arg(const char *name) { return String(args[name].c_str()); }
  String arg(int i) { return String(std::next(args.begin(), i)->second.c_str()); }
  std::string askedUser, askedPass;  // what the last authenticate() checked against
  bool authenticate(const char *user, const char *pass) { askedUser = user; askedPass = pass; return loginOk; }
  void requestAuthentication() { status = 401; }
  void requestAuthentication(HTTPAuthMethod, const char *, const String &text) { status = 401; body = text.s; }
  void send(int code, const char *type, const String &text) { status = code; body = text.s; sent += std::string("type ") + type + "\n"; }
  void send(int code) { status = code; }
  void send_P(int code, const char *, const char *data, size_t n) { status = code; body.assign(data, n); }
  void sendHeader(const char *name, const String &value) {
    if (std::string(name) == "Location") location = value.s;
    sent += std::string(name) + ": " + value.s + "\n";
  }
  HTTPUpload &upload() { return up; }
};
