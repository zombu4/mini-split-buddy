// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host stand-in for LibreTiny's WiFi library, as far as src/hal/ambz2/ uses it in the host tests. softAP() and begin()
// keep what LibreTiny 1.14.0 does with a password (WiFiAP.cpp, WiFiSTA.cpp, WiFi.cpp validate): none leaves the stored
// pointer null, and its length is taken before the SDK is called. The SDK call goes to __wrap_..., as the linker's
// --wrap makes it in the firmware.
#pragma once
#include <Arduino.h>
#include <string>
#include "wifi_conf.h"

extern "C" {
int __wrap_wifi_connect(char *ssid, rtw_security_t security_type, char *password, int ssid_len, int password_len,
                        int key_id, void *semaphore);
int __wrap_wifi_start_ap(char *ssid, rtw_security_t security_type, char *password, int ssid_len, int password_len,
                         int channel);
}

struct IPAddress {
  uint8_t b[4];
  IPAddress() : b{0, 0, 0, 0} {}
  IPAddress(uint8_t a, uint8_t c, uint8_t d, uint8_t e) : b{a, c, d, e} {}
  uint8_t operator[](int i) const { return b[i]; }
};

enum { WIFI_MODE_STA = 1, WIFI_MODE_AP = 2, WIFI_MODE_APSTA = 3 };
enum { WL_CONNECTED = 3, WL_DISCONNECTED = 6 };
enum EventId { ARDUINO_EVENT_WIFI_STA_DISCONNECTED = 1 };
struct EventInfo {
  struct {
    int reason;
  } wifi_sta_disconnected;
};

struct FakeWiFi {
  struct Network {
    std::string ssid, pass;
    bool set = false, hasPass = false;
  } sta, ap;
  int nullLengths = 0;  // lengths LibreTiny would have taken of a null password
  int mode_ = 0;

  static bool valid(const char *ssid, const char *pass) {
    if (!ssid || !*ssid || strlen(ssid) > 32) return false;
    return !pass || (strlen(pass) >= 8 && strlen(pass) <= 64);
  }
  int call(Network &n, bool softAp) {
    char *ssid = const_cast<char *>(n.ssid.c_str());
    char *pass = n.hasPass ? const_cast<char *>(n.pass.c_str()) : nullptr;
    if (!pass) nullLengths++;
    const int len = pass ? static_cast<int>(n.pass.size()) : 0;
    const rtw_security_t auth = pass ? RTW_SECURITY_WPA2_AES_PSK : RTW_SECURITY_OPEN;
    return softAp ? __wrap_wifi_start_ap(ssid, auth, pass, static_cast<int>(n.ssid.size()), len, 1)
                  : __wrap_wifi_connect(ssid, auth, pass, static_cast<int>(n.ssid.size()), len, -1, nullptr);
  }
  bool store(Network &n, const char *ssid, const char *pass) {
    if (!valid(ssid, pass)) return false;
    n.ssid = ssid;
    n.hasPass = pass != nullptr;
    n.pass = pass ? pass : "";
    n.set = true;
    return true;
  }
  int begin(const char *ssid, const char *pass) { return store(sta, ssid, pass) ? call(sta, false) : -1; }
  bool softAP(const char *ssid, const char *pass) { return store(ap, ssid, pass) && call(ap, true) >= 0; }
  // What a change of mode does with a network that was set (WiFiGeneric.cpp, restoreSTAConfig / restoreAPConfig).
  void restore() {
    if (sta.set) call(sta, false);
    if (ap.set) call(ap, true);
  }
  bool mode(int m) { mode_ = m; return true; }
  bool enableAP(bool) { return true; }
  bool softAPConfig(IPAddress, IPAddress, IPAddress) { return true; }
  bool softAPdisconnect(bool) { return true; }
  int softAPgetStationNum() { return 2; }
  bool setAutoReconnect(bool) { return true; }
  bool setHostname(const char *) { return true; }
  bool config(IPAddress, IPAddress, IPAddress, IPAddress = IPAddress()) { return true; }
  bool disconnect(bool) { return true; }
  int status() { return WL_DISCONNECTED; }
  int RSSI() { return 0; }
  String SSID() { return String(sta.ssid.c_str()); }
  IPAddress localIP() { return IPAddress(); }
  IPAddress gatewayIP() { return IPAddress(); }
  IPAddress subnetMask() { return IPAddress(); }
  IPAddress dnsIP() { return IPAddress(); }
  IPAddress softAPIP() { return IPAddress(192, 168, 4, 1); }
  uint16_t onEvent(void (*)(EventId, EventInfo), EventId) { return 1; }
};
inline FakeWiFi WiFi;
