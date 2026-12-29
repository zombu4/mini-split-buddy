// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// wifi.cpp - see wifi_inl.h. LibreTiny sources cited: cores/realtek-amb/arduino/libraries/WiFi/.
#include <Arduino.h>
#include <WiFi.h>
#include "../wifi.h"

extern "C" {
#include <lwip/dns.h>
#include <wifi_conf.h>
}

// An open network. LibreTiny 1.14.0 takes strlen() of the stored password before it calls the SDK (WiFiAP.cpp softAP,
// WiFiSTA.cpp reconnect) and stores none for an open network, so the pointer is null there. It is therefore always
// given a password: for an open network OPEN_MARK (8 characters, the shortest validate() of the core's WiFi.cpp takes),
// and the wrappers below (-Wl,--wrap in platformio.ini) turn that back into an open network on the way to the SDK. The
// two flags say which network was asked for as open; they stay set for LibreTiny's own restore of that network after a
// mode change (WiFiGeneric.cpp, restoreSTAConfig / restoreAPConfig), which passes the stored password on.
static const char OPEN_MARK[] = "\x01open\x02\x03\x04";
static bool apOpen = false;
static bool staOpen = false;

// password, password_len and type of an SDK call, changed to an open network if LibreTiny passes the mark of one.
static void openIfMarked(bool open, rtw_security_t &type, char *&password, int &password_len) {
  static char none[] = "";
  if (!open || !password || strcmp(password, OPEN_MARK)) return;
  type = RTW_SECURITY_OPEN;
  password = none;
  password_len = 0;
}

extern "C" {
int __real_wifi_connect(char *ssid, rtw_security_t security_type, char *password, int ssid_len, int password_len,
                        int key_id, void *semaphore);
int __real_wifi_start_ap(char *ssid, rtw_security_t security_type, char *password, int ssid_len, int password_len,
                         int channel);

int __wrap_wifi_connect(char *ssid, rtw_security_t security_type, char *password, int ssid_len, int password_len,
                        int key_id, void *semaphore) {
  openIfMarked(staOpen, security_type, password, password_len);
  return __real_wifi_connect(ssid, security_type, password, ssid_len, password_len, key_id, semaphore);
}

int __wrap_wifi_start_ap(char *ssid, rtw_security_t security_type, char *password, int ssid_len, int password_len,
                         int channel) {
  openIfMarked(apOpen, security_type, password, password_len);
  return __real_wifi_start_ap(ssid, security_type, password, ssid_len, password_len, channel);
}
}

namespace hal::wifi {
static char host[64] = "";
static bool modeSet = false;    // the WiFi stack is up
static bool staticSet = false;  // a static address is configured
static bool apRunning = false;

// The soft AP has the address the ESP8266 build has, which the pages name (web.cpp); the SDK's own default is
// 192.168.43.1 (cores/realtek-amb/base/config/main.h).
static const IPAddress AP_ADDRESS(192, 168, 4, 1), AP_MASK(255, 255, 255, 0);

void setHostname(const char *name) {
  strlcpy(host, name, sizeof(host));
  if (modeSet) WiFi.setHostname(host);
}

void setStationMode(bool withAp) {
  WiFi.mode(withAp ? WIFI_MODE_APSTA : WIFI_MODE_STA);
  modeSet = true;
  if (!withAp) apRunning = false;
  // LwIP_Init() in the first mode change resets the interfaces, so both settings are applied after it.
  WiFi.setAutoReconnect(false);
  if (host[0]) WiFi.setHostname(host);
}

void setStaticAddress(const uint8_t *ip, const uint8_t *gateway, const uint8_t *netmask, const uint8_t *dns) {
  staticSet = true;
  WiFi.config(IPAddress(ip[0], ip[1], ip[2], ip[3]), IPAddress(gateway[0], gateway[1], gateway[2], gateway[3]),
              IPAddress(netmask[0], netmask[1], netmask[2], netmask[3]),
              IPAddress(dns[0], dns[1], dns[2], dns[3]));
}

// config() with no address runs DHCP at once, which blocks while no network is joined (WiFiSTA.cpp). join() runs DHCP
// itself when no static address is set, so the call is made only to take a static address back.
void setDhcp() {
  if (!staticSet) return;
  staticSet = false;
  const IPAddress none(0, 0, 0, 0);
  WiFi.config(none, none, none);
}

// begin() takes no passphrase shorter than 8 characters (WiFi.cpp, validate): such a network is not joined.
void joinNetwork(const char *ssid, const char *pass) {
  staOpen = !pass || !pass[0];
  WiFi.begin(ssid, staOpen ? OPEN_MARK : pass);
}

// softAP() reports an interface it could not enable as success (WiFiAP.cpp), so that step is taken and checked first.
// Its DHCP server takes its range from the interface address, which is set before (dhcps.c, dhcps_init).
bool startAp(const char *ssid, const char *pass) {
  if (!ssid || !ssid[0] || strlen(ssid) > 32) return false;
  if (!WiFi.enableAP(true)) return false;
  modeSet = true;
  if (!WiFi.softAPConfig(AP_ADDRESS, AP_ADDRESS, AP_MASK)) return false;
  apOpen = !pass || !pass[0];
  apRunning = WiFi.softAP(ssid, apOpen ? OPEN_MARK : pass);
  return apRunning;
}

void stopAp() {
  apRunning = false;
  WiFi.softAPdisconnect(true);
}

// With no access point the SDK's query fails and LibreTiny then returns the list's capacity (WiFiAP.cpp), which would
// read as a full access point.
int apStations() { return apRunning ? WiFi.softAPgetStationNum() : 0; }

String secondDns() {
  const ip_addr_t *d = dns_getserver(1);
  if (!d || ip_addr_isany(d)) return String();
  return String(ipaddr_ntoa(d));
}
}
