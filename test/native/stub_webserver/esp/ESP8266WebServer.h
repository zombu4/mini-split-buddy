// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// The class of lib/MsbWebServer's ESP8266WebServer.h as far as its Parsing-impl.h and test_webparser.cpp use it;
// arg() and hasArg() read the arrays as ESP8266WebServer-impl.h does.
#pragma once
#include <Arduino.h>
#include <WiFiClient.h>
#include <detail/mimetable.h>
#include <MsbLimits.h>
#include <functional>
#include <memory>

#ifndef HTTP_UPLOAD_BUFLEN
#define HTTP_UPLOAD_BUFLEN 1024
#endif
#define DBGWS(...) do {} while (0)

enum HTTPMethod { HTTP_ANY, HTTP_GET, HTTP_HEAD, HTTP_POST, HTTP_PUT, HTTP_PATCH, HTTP_DELETE, HTTP_OPTIONS };
enum HTTPUploadStatus { UPLOAD_FILE_START, UPLOAD_FILE_WRITE, UPLOAD_FILE_END, UPLOAD_FILE_ABORTED };

struct HTTPUpload {
  HTTPUploadStatus status;
  String filename, name, type;
  size_t totalSize, currentSize, contentLength;
  uint8_t buf[HTTP_UPLOAD_BUFLEN];
};

namespace esp8266webserver {

template <typename ServerType>
class ESP8266WebServerTemplate {
 public:
  using ClientType = typename ServerType::ClientType;
  enum ClientFuture { CLIENT_REQUEST_CAN_CONTINUE, CLIENT_REQUEST_IS_HANDLED, CLIENT_MUST_STOP, CLIENT_IS_GIVEN };
  typedef String (*ContentTypeFunction)(const String &);
  struct RequestHandlerType {
    std::function<void(ESP8266WebServerTemplate &, HTTPUpload &)> onUpload;
    bool canHandle(HTTPMethod, const String &) { return true; }
    bool canUpload(const String &) { return true; }
    void upload(ESP8266WebServerTemplate &server, const String &, HTTPUpload &u) { onUpload(server, u); }
    RequestHandlerType *next() { return nullptr; }
  };
  struct RequestArgument { String key, value; };

  RequestHandlerType handler;

  explicit ESP8266WebServerTemplate(const std::vector<String> &collected = {}) {
    _firstHandler = &handler;
    _headerKeysCount = static_cast<int>(collected.size());
    _currentHeaders = new RequestArgument[collected.size() + 1];
    for (size_t i = 0; i < collected.size(); i++) _currentHeaders[i].key = collected[i];
  }
  ~ESP8266WebServerTemplate() {
    delete[] _currentHeaders;
    delete[] _currentArgs;
    delete[] _postArgs;
  }

  // true: the request is one a handler would get
  bool parse(ClientType &client) { return _parseRequest(client) == CLIENT_REQUEST_CAN_CONTINUE; }
  void msbLongUpload() { _msbLong = true; }
  int args() const { return _currentArgCount; }
  String arg(const String &name) const {
    for (int j = 0; j < _postArgsLen; ++j)
      if (_postArgs[j].key == name) return _postArgs[j].value;
    for (int i = 0; i < _currentArgCount + _currentArgsHavePlain; ++i)
      if (_currentArgs[i].key == name) return _currentArgs[i].value;
    return String();
  }
  bool hasArg(const String &name) const {
    for (int j = 0; j < _postArgsLen; ++j)
      if (_postArgs[j].key == name) return true;
    for (int i = 0; i < _currentArgCount + _currentArgsHavePlain; ++i)
      if (_currentArgs[i].key == name) return true;
    return false;
  }
  static String urlDecode(const String &text);

 protected:
  ClientFuture _parseRequest(ClientType &client);
  bool _parseArguments(const String &data);
  int _parseArgumentsPrivate(const String &data,
                             std::function<void(String &, String &, const String &, int, int, int, int)> handler);
  bool _parseForm(ClientType &client, const String &boundary, uint32_t len);
  bool _parseFormUploadAborted();
  void _uploadWriteByte(uint8_t b);
  int _uploadReadByte(ClientType &client);
  bool _collectHeader(const char *headerName, const char *headerValue);
  int _msbReadByte(ClientType &client);
  bool _msbReadLine(ClientType &client, String &line);
  bool _msbReadHeader(ClientType &client, String &line);
  bool _msbHeaderUsed(const String &line) const;
  bool _msbLate() const;
  bool _msbFail();

  std::function<ClientFuture(const String &, const String &, WiFiClient *, ContentTypeFunction)> _hook;
  HTTPMethod _currentMethod = HTTP_ANY;
  String _currentUri, _hostHeader;
  uint8_t _currentVersion = 0;
  bool _keepAlive = false, _chunked = false;
  RequestHandlerType *_currentHandler = nullptr, *_firstHandler = nullptr;
  int _currentArgCount = 0;
  RequestArgument *_currentArgs = nullptr;
  int _currentArgsHavePlain = 0;
  std::unique_ptr<HTTPUpload> _currentUpload;
  int _postArgsLen = 0;
  RequestArgument *_postArgs = nullptr;
  int _headerKeysCount = 0;
  RequestArgument *_currentHeaders = nullptr;
  uint32_t _msbStart = 0, _msbBytes = 0, _msbFieldBytes = 0;
  bool _msbLong = false, _msbFile = false;
};

}  // namespace esp8266webserver
