// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ESP8266WiFi.h stub for the host-side tests: only what proto_midea.cpp and bridge.cpp call. IPAddress and
// WiFi.isConnected / RSSI / localIP have the shapes of the ESP8266 core (cores/esp8266/IPAddress.h,
// libraries/ESP8266WiFi/src/ESP8266WiFiSTA.h), WiFiServer and WiFiClient those of
// libraries/ESP8266WiFi/src/WiFiServer.h and WiFiClient.h; the test sets the values the functions return.
#pragma once
#include <Arduino.h>
#include <cstdint>
#include <vector>

class IPAddress {
 public:
  uint8_t b[4] = {0, 0, 0, 0};
  IPAddress() {}
  IPAddress(uint8_t a0, uint8_t a1, uint8_t a2, uint8_t a3) { b[0] = a0; b[1] = a1; b[2] = a2; b[3] = a3; }
  explicit IPAddress(const uint8_t *a) { memcpy(b, a, 4); }
  uint8_t operator[](int index) const { return b[index]; }
  bool isSet() const { return b[0] || b[1] || b[2] || b[3]; }
  String toString() const { return String("peer"); }
};

// The far end of one TCP connection: the test fills toDongle and reads fromDongle; open = false is a disconnect.
struct TcpPeer {
  bool open = true;
  size_t room = 65536;  // what availableForWrite() reports: 0 is a client that takes no more data
  bool waits = false;   // write() waits for acknowledgements and sends all, as the core does (ClientContext.h)
  std::vector<uint8_t> toDongle, fromDongle;
  unsigned long timeout = 5000;  // the longest a write waits (WiFiClient.cpp:80)
  bool stuck = false, aborted = false;  // flush() times out; abort() was called
};

class WiFiClient {
 public:
  TcpPeer *peer = nullptr;
  operator bool() const { return peer && peer->open; }
  uint8_t connected() { return peer && peer->open; }
  void stop(unsigned = 0) {
    if (peer) peer->open = false;
    peer = nullptr;
  }
  // false: what was written has not been acknowledged in time (ClientContext.h, wait_until_acked).
  bool flush(unsigned = 0) { return !peer || !peer->stuck; }
  void abort() {
    if (peer) peer->aborted = true;
    stop();
  }
  void setNoDelay(bool) {}
  void setSync(bool) {}
  void setTimeout(unsigned long ms) {
    if (peer) peer->timeout = ms;
  }
  int available() { return connected() ? static_cast<int>(peer->toDongle.size()) : 0; }
  int read(uint8_t *buf, size_t size) {
    size_t n = 0;
    for (; n < size && available() > 0; n++) {
      buf[n] = peer->toDongle.front();
      peer->toDongle.erase(peer->toDongle.begin());
    }
    return static_cast<int>(n);
  }
  int availableForWrite() { return connected() ? static_cast<int>(peer->room) : 0; }
  size_t write(const uint8_t *buf, size_t size) {
    if (!connected()) return 0;
    if (size > peer->room && !peer->waits) size = peer->room;
    peer->fromDongle.insert(peer->fromDongle.end(), buf, buf + size);
    return size;
  }
  size_t print(const char *text) { return write(reinterpret_cast<const uint8_t *>(text), strlen(text)); }
  IPAddress remoteIP() { return IPAddress(); }
};

class WiFiServer {
 public:
  // A connection waiting to be accepted by the listening server; set by the test.
  static inline TcpPeer *incoming = nullptr;
  explicit WiFiServer(uint16_t) {}
  void begin() {}
  void setNoDelay(bool) {}
  void stop() {}
  bool hasClient() { return incoming != nullptr; }
  WiFiClient accept() {
    WiFiClient c;
    c.peer = incoming;
    incoming = nullptr;
    return c;
  }
};

// What hal/esp8266/wifi_inl.h and web.cpp call besides (libraries/ESP8266WiFi/src/ESP8266WiFi*.h).
enum WiFiMode_t { WIFI_OFF, WIFI_STA, WIFI_AP, WIFI_AP_STA };
enum WiFiSleepType_t { WIFI_NONE_SLEEP = 0, WIFI_LIGHT_SLEEP = 1, WIFI_MODEM_SLEEP = 2 };  // core ESP8266WiFiType.h
enum wl_status_t { WL_IDLE_STATUS = 0, WL_CONNECTED = 3 };
struct WiFiEventStationModeDisconnected { int reason = 0; };
typedef void *WiFiEventHandler;

class WiFiStub {
 public:
  bool connected = false;
  int8_t rssi = 0;
  IPAddress ip;
  bool isConnected() { return connected; }
  WiFiSleepType_t sleep = WIFI_MODEM_SLEEP;  // the core's default
  float outputPower = 0;
  WiFiSleepType_t getSleepMode() { return sleep; }
  bool setSleepMode(WiFiSleepType_t t) { sleep = t; return true; }
  void setOutputPower(float dbm) { outputPower = dbm; }
  int8_t RSSI() { return rssi; }
  IPAddress localIP() { return ip; }
  IPAddress gateway, mask, dns[2];
  IPAddress gatewayIP() { return gateway; }
  IPAddress subnetMask() { return mask; }
  IPAddress dnsIP(int n = 0) { return dns[n]; }
  IPAddress softAPIP() { return IPAddress(); }
  String SSID() { return String(""); }
  wl_status_t status() { return connected ? WL_CONNECTED : WL_IDLE_STATUS; }
  void persistent(bool) {}
  void setAutoReconnect(bool) {}
  void hostname(const char *) {}
  void mode(WiFiMode_t) {}
  void config(IPAddress, IPAddress, IPAddress, IPAddress = IPAddress()) {}
  void disconnect(bool) {}
  void begin(const char *, const char *) {}
  bool softAP(const char *, const char * = nullptr) { return true; }
  void softAPdisconnect(bool) {}
  int softAPgetStationNum() { return 0; }
  template <class F> WiFiEventHandler onStationModeDisconnected(F) { return nullptr; }
};
extern WiFiStub WiFi;
