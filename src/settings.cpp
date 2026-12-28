// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// settings.cpp - see settings.h.
#include "settings.h"
#include "acuart.h"
#include "proto/protocol.h"
#include "tzrule.h"
#include <Arduino.h>  // PROGMEM, PSTR, memcpy_P
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

// Pin rules (acuart.h): GPIO 6..11 are the SPI flash pins.
bool pinAllowed(int pin) {
  if (pin < 0 || pin > 16) return false;
  if (pin >= 6 && pin <= 11) return false;
  return true;
}

// The accepted ranges of the number fields: checkRecord() refuses what is outside, and the description gives the same
// numbers to the settings page.
static const int32_t POLL_MIN = 1000, POLL_MAX = 600000;       // ms
static const int32_t REPLY_MIN = 100, REPLY_MAX = 5000;        // ms
static const int32_t PACKET_MIN = 50, PACKET_MAX = 1000;       // ms
static const int32_t TZ_MIN = -720, TZ_MAX = 840;              // minutes, of the old name tz_offset_min
static const char OFFSET_KEY[] = "tz_offset_min";
static const char TZ_REFUSED[] = "Time zone: pick one from the list or enter a POSIX rule such as EST5EDT,M3.2.0,M11.1.0";
static const int32_t HOUR_MAX = 23, MINUTE_MAX = 59;
static const int32_t PORT_MIN = 1, PORT_MAX = 65535;           // the bridge port also excludes 80 and 8266

#define FLD(n, t, m, r, a, g) {n, t, (uint16_t)offsetof(Config, m), (uint8_t)sizeof(((Config *)0)->m), r, a, g, 0, 0}
#define NUM(n, t, m, r, a, g, lo, hi) \
  {n, t, (uint16_t)offsetof(Config, m), (uint8_t)sizeof(((Config *)0)->m), r, a, g, lo, hi}

const SettingsField SETTINGS_FIELDS[] = {
    FLD("wifi_ssid", F_STR, wifi_ssid, true, 0, G_WIFI),
    FLD("wifi_pass", F_PASS, wifi_pass, true, 0, G_WIFI),
    FLD("hostname", F_STR, hostname, true, 0, G_WIFI),
    FLD("static_ip", F_BOOL, static_ip, true, 0, G_NET),
    FLD("ip", F_IP, ip, true, 0, G_NET),
    FLD("gateway", F_IP, gateway, true, 0, G_NET),
    FLD("netmask", F_IP, netmask, true, 0, G_NET),
    FLD("dns", F_IP, dns, true, 0, G_NET),
    FLD("ap_ssid", F_STR, ap_ssid, true, 0, G_AP),
    FLD("ap_pass", F_PASS, ap_pass, true, 0, G_AP),
    FLD("ap_always", F_BOOL, ap_always, true, 0, G_AP),
    FLD("protocol", F_PROTO, protocol, false, SET_APPLY_UART, G_UNIT),
    FLD("haier_variant", F_HAIER, haier_variant, false, SET_APPLY_UART, G_UNIT),
    FLD("uart_mode", F_UARTMODE, uart_mode, false, SET_APPLY_UART, G_UNIT),
    FLD("rx_pin", F_I8PIN, rx_pin, false, SET_APPLY_UART, G_UNIT),
    FLD("tx_pin", F_I8PIN, tx_pin, false, SET_APPLY_UART, G_UNIT),
    FLD("invert", F_BOOL, invert, false, SET_APPLY_UART, G_UNIT),
    FLD("aux_enabled", F_BOOL, aux_enabled, false, SET_APPLY_UART, G_AUX),
    FLD("ping_reply", F_BOOL, ping_reply, false, 0, G_AUX),
    NUM("poll_ms", F_U32, poll_ms, false, 0, G_AUX, POLL_MIN, POLL_MAX),
    NUM("reply_timeout_ms", F_U16, reply_timeout_ms, false, 0, G_AUX, REPLY_MIN, REPLY_MAX),
    NUM("packet_timeout_ms", F_U16, packet_timeout_ms, false, 0, G_AUX, PACKET_MIN, PACKET_MAX),
    FLD("display_inverted", F_BOOL, display_inverted, false, 0, G_AUX),
    FLD("hlouver_off_value", F_HLOFF, hlouver_off_value, false, 0, G_AUX),
    FLD("mqtt_enabled", F_BOOL, mqtt_enabled, false, SET_APPLY_MQTT, G_MQTT),
    FLD("mqtt_host", F_STR, mqtt_host, false, SET_APPLY_MQTT, G_MQTT),
    NUM("mqtt_port", F_U16, mqtt_port, false, SET_APPLY_MQTT, G_MQTT, PORT_MIN, PORT_MAX),
    FLD("mqtt_user", F_STR, mqtt_user, false, SET_APPLY_MQTT, G_MQTT),
    FLD("mqtt_pass", F_PASS, mqtt_pass, false, SET_APPLY_MQTT, G_MQTT),
    FLD("mqtt_prefix", F_STR, mqtt_prefix, false, SET_APPLY_MQTT, G_MQTT),
    FLD("mqtt_discovery", F_BOOL, mqtt_discovery, false, SET_APPLY_MQTT, G_MQTT),
    FLD("mqtt_disc_prefix", F_STR, mqtt_disc_prefix, false, SET_APPLY_MQTT, G_MQTT),
    FLD("bridge_enabled", F_BOOL, bridge_enabled, false, SET_APPLY_BRIDGE, G_BRIDGE),
    NUM("bridge_port", F_U16, bridge_port, false, SET_APPLY_BRIDGE, G_BRIDGE, PORT_MIN, PORT_MAX),
    FLD("bridge_pause_engine", F_BOOL, bridge_pause_engine, false, 0, G_BRIDGE),
    FLD("clean_enabled", F_BOOL, clean_enabled, false, 0, G_CLEAN),
    FLD("clean_weekday", F_WEEKDAY, clean_weekday, false, 0, G_CLEAN),
    NUM("clean_hour", F_U8, clean_hour, false, 0, G_CLEAN, 0, HOUR_MAX),
    NUM("clean_minute", F_U8, clean_minute, false, 0, G_CLEAN, 0, MINUTE_MAX),
    FLD("ntp_server", F_STR, ntp_server, true, 0, G_TIME),
    FLD("time_zone", F_TZ, time_zone, false, SET_APPLY_TIME, G_TIME),
    FLD("web_user", F_STR, web_user, false, 0, G_SEC),
    FLD("web_pass", F_PASS, web_pass, false, 0, G_SEC),
    FLD("ota_pass", F_PASS, ota_pass, true, 0, G_SEC),
    FLD("led_pin", F_I8PIN, led_pin, false, SET_APPLY_PINS, G_PINS),
    FLD("led_inverted", F_BOOL, led_inverted, false, SET_APPLY_PINS, G_PINS),
    FLD("button_pin", F_I8PIN, button_pin, false, SET_APPLY_PINS, G_PINS),
};
const size_t SETTINGS_NFIELDS = sizeof(SETTINGS_FIELDS) / sizeof(SETTINGS_FIELDS[0]);

const char *const SETTINGS_PROTO_CHOICES[] = {"Auto-detect", "AUX", "Midea", "Haier", "TCL"};
const char *const SETTINGS_WEEKDAYS[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
const char *const SETTINGS_HAIER_CHOICES[] = {"smartAir2", "hOn"};

// ---------------------------------------------------------------- texts
// The texts of the settings page are kept in flash: a plain literal takes RAM for as long as the firmware runs. A table
// in flash holds its texts as arrays inside it, and an entry is copied out before it is used.
struct GroupText {
  char id[8], title[28];
};
static const GroupText GROUPS[G_COUNT] PROGMEM = {
    {"wifi", "Wi-Fi"},           {"net", "Network"},       {"ap", "Setup hotspot"},
    {"unit", "Unit connection"}, {"aux", "AUX timing"},    {"mqtt", "Home Assistant and MQTT"},
    {"bridge", "TCP bridge"},    {"clean", "Weekly self clean"}, {"time", "Time"},
    {"sec", "Security"},         {"pins", "Board pins"},
};

struct FieldText {
  char name[20], label[40], unit[4], help[96];
};
static const FieldText TEXTS[] PROGMEM = {
    {"wifi_ssid", "Network name", "", ""},
    {"wifi_pass", "Password", "", ""},
    {"hostname", "Device name", "", "Letters, digits and hyphens, up to 24. Reachable as name.local."},
    {"static_ip", "Fixed address", "", "Off: the router assigns the address."},
    {"ip", "Address", "", ""},
    {"gateway", "Gateway", "", ""},
    {"netmask", "Subnet mask", "", ""},
    {"dns", "DNS server", "", "Only with a fixed address. Otherwise the router's DNS server is used."},
    {"ap_ssid", "Hotspot name", "", "Empty: the device name. The hotspot opens when Wi-Fi cannot connect."},
    {"ap_pass", "Hotspot password", "", "8 to 63 characters. Empty: open hotspot."},
    {"ap_always", "Keep the hotspot on", "", ""},
    {"protocol", "Protocol", "", "Auto-detect only listens. Use Detect protocol on the control page to ask the unit."},
    {"haier_variant", "Haier command set", "", ""},
    {"uart_mode", "Wiring", "", ""},
    {"rx_pin", "Receive pin", "", "Software serial only."},
    {"tx_pin", "Send pin", "", "Software serial only."},
    {"invert", "Inverted signal levels", "", ""},
    {"aux_enabled", "Talk to the unit", "", ""},
    {"ping_reply", "Answer the unit's pings", "", ""},
    {"poll_ms", "Status interval", "ms", ""},
    {"reply_timeout_ms", "Reply timeout", "ms", ""},
    {"packet_timeout_ms", "Frame timeout", "ms", ""},
    {"display_inverted", "Display bit inverted", "", "For units that report the display switch the other way round."},
    {"hlouver_off_value", "Left-right louver off value", "", ""},
    {"mqtt_enabled", "Use MQTT", "", ""},
    {"mqtt_host", "Broker", "", ""},
    {"mqtt_port", "Port", "", ""},
    {"mqtt_user", "User", "", ""},
    {"mqtt_pass", "Password", "", "Sent only together with a user."},
    {"mqtt_prefix", "Base topic", "", "Empty: the device name."},
    {"mqtt_discovery", "Announce to Home Assistant", "", ""},
    {"mqtt_disc_prefix", "Discovery prefix", "", "Empty: homeassistant."},
    {"bridge_enabled", "Raw TCP bridge", "", ""},
    {"bridge_port", "Port", "", ""},
    {"bridge_pause_engine", "Stay quiet while a client is connected", "",
     "The dongle sends nothing to the unit while a bridge client is connected."},
    {"clean_enabled", "Run a self clean every week", "",
     "Only on units that can start one, and only while the unit is off."},
    {"clean_weekday", "Day", "", ""},
    {"clean_hour", "Hour", "", "Local time in the time zone under Time."},
    {"clean_minute", "Minute", "", ""},
    {"ntp_server", "Time server", "", ""},
    {"time_zone", "Time zone", "", "Daylight saving time follows the zone's rules."},
    {"web_user", "Web page user", "", "Empty: no login."},
    {"web_pass", "Web page password", "", ""},
    {"ota_pass", "Over-the-air update password", "", ""},
    {"led_pin", "Status LED", "", ""},
    {"led_inverted", "LED lights when the pin is low", "", ""},
    {"button_pin", "Button", "", "Holding it for 10 seconds resets every setting."},
};

static std::string fromFlash(PGM_P p) {
  std::string s(strlen_P(p), '\0');
  memcpy_P(&s[0], p, s.size());
  return s;
}

static FieldText textOf(const SettingsField &f) {
  FieldText t;
  for (const FieldText &e : TEXTS) {
    memcpy_P(&t, &e, sizeof(t));
    if (!strcmp(t.name, f.name)) return t;
  }
  memset(&t, 0, sizeof(t));  // every field has a text (test_settings.cpp)
  return t;
}

static GroupText groupOf(uint8_t g) {
  GroupText t;
  memcpy_P(&t, &GROUPS[g], sizeof(t));
  return t;
}

std::string settingsFieldTitle(const SettingsField &f) {
  return std::string(groupOf(f.group).title) + ": " + textOf(f).label;
}

// The pins a pin field offers: -1 (none) and every GPIO pinAllowed() takes.
static const int8_t PIN_CHOICES[] = {-1, 0, 1, 2, 3, 4, 5, 12, 13, 14, 15, 16};

static std::string pinName(int pin) {
  switch (pin) {
    case -1: return fromFlash(PSTR("none"));
    case 0: return fromFlash(PSTR("GPIO0 (boot strap: must be high at boot)"));
    case 1: return fromFlash(PSTR("GPIO1 (UART0 TX)"));
    case 2: return fromFlash(PSTR("GPIO2 (boot strap: must be high at boot)"));
    case 3: return fromFlash(PSTR("GPIO3 (UART0 RX)"));
    case 15: return fromFlash(PSTR("GPIO15 (boot strap: must be low at boot)"));
    case 16: return fromFlash(PSTR("GPIO16 (no interrupts: not for soft RX)"));
    default: return "GPIO" + std::to_string(pin);
  }
}

bool settingsOption(const SettingsField &f, size_t i, int &value, std::string &label) {
  value = static_cast<int>(i);
  switch (f.type) {
    case F_I8PIN:
      if (i >= sizeof(PIN_CHOICES)) return false;
      value = PIN_CHOICES[i];
      label = pinName(value);
      return true;
    case F_UARTMODE:
      switch (i) {
        // Short enough for a select box on a phone: the hardware UART0 and its two other pin sets.
        case UART_HW0: label = fromFlash(PSTR("UART0: TX GPIO1, RX GPIO3")); return true;
        case UART_HW0_SWAP: label = fromFlash(PSTR("Swapped: TX GPIO15, RX GPIO13")); return true;
        case UART_HW0_TX2: label = fromFlash(PSTR("UART0: TX GPIO2, RX GPIO3")); return true;
        case UART_SOFT: label = fromFlash(PSTR("Software serial on the pins below")); return true;
        default: return false;
      }
    case F_HLOFF:
      if (i > 1) return false;
      value = i ? 0x20 : 0xE0;
      label = i ? fromFlash(PSTR("0x20 (AUX)")) : fromFlash(PSTR("0xE0 (GrKoR default, Rovex / Royal Clima)"));
      return true;
    case F_PROTO:
      if (i > PROTO_TCL) return false;
      label = SETTINGS_PROTO_CHOICES[i];
      return true;
    case F_HAIER:
      if (i > 1) return false;
      label = SETTINGS_HAIER_CHOICES[i];
      return true;
    case F_WEEKDAY:
      if (i > 6) return false;
      label = SETTINGS_WEEKDAYS[i];
      return true;
    default: return false;
  }
}

static bool isZero(const uint8_t *a) { return !(a[0] | a[1] | a[2] | a[3]); }

std::string settingsAddress(const uint8_t *a) {
  if (isZero(a)) return std::string();
  char b[16];
  snprintf(b, sizeof(b), "%u.%u.%u.%u", a[0], a[1], a[2], a[3]);
  return std::string(b);
}

const char *settingsMqttBase(const Config &c) { return c.mqtt_prefix[0] ? c.mqtt_prefix : c.hostname; }

const char *settingsDiscoveryPrefix(const Config &c) {
  return c.mqtt_disc_prefix[0] ? c.mqtt_disc_prefix : "homeassistant";
}

std::string settingsStoredStatic(const Config &c, const SettingsField &f) {
  if (f.type != F_IP || isZero(c.ip)) return std::string();
  return settingsAddress(reinterpret_cast<const uint8_t *>(&c) + f.off);
}

std::string settingsValue(const Config &c, const SettingsField &f) {
  const uint8_t *p = reinterpret_cast<const uint8_t *>(&c) + f.off;
  switch (f.type) {
    case F_STR: case F_TZ: return std::string(reinterpret_cast<const char *>(p));
    case F_PASS: return std::string();
    case F_BOOL: case F_U8: case F_UARTMODE: case F_HLOFF: case F_HAIER: case F_WEEKDAY: return std::to_string(*p);
    case F_PROTO: return std::to_string(c.proto_detected == 1 && c.protocol <= PROTO_TCL ? c.protocol : PROTO_NONE);
    case F_I8PIN: return std::to_string(*reinterpret_cast<const int8_t *>(p));
    case F_U16: { uint16_t v; memcpy(&v, p, 2); return std::to_string(v); }
    case F_U32: { uint32_t v; memcpy(&v, p, 4); return std::to_string(v); }
    case F_IP: return c.static_ip ? settingsAddress(p) : std::string();
  }
  return std::string();
}

// ---------------------------------------------------------------- reading values
static std::string trimmed(const std::string &s) {
  size_t a = 0, b = s.size();
  while (a < b && isspace(static_cast<unsigned char>(s[a]))) a++;
  while (b > a && isspace(static_cast<unsigned char>(s[b - 1]))) b--;
  return s.substr(a, b - a);
}

static std::string lowered(std::string s) {
  for (char &c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
  return s;
}

static int readBool(const std::string &v) {
  const std::string s = lowered(v);
  if (s == "1" || s == "on" || s == "true" || s == "yes") return 1;
  if (s == "0" || s == "off" || s == "false" || s == "no") return 0;
  return -1;
}

// A whole decimal number within lo..hi and nothing else.
static bool readNumber(const std::string &v, long long lo, long long hi, long long &out) {
  if (v.empty()) return false;
  char *end = nullptr;
  errno = 0;
  out = strtoll(v.c_str(), &end, 10);
  return !errno && end == v.c_str() + v.size() && out >= lo && out <= hi;
}

// Four decimal numbers 0..255 separated by dots.
static bool readAddress(const std::string &v, uint8_t *out) {
  size_t i = 0;
  for (int k = 0; k < 4; k++) {
    unsigned x = 0, digits = 0;
    while (i < v.size() && v[i] >= '0' && v[i] <= '9' && digits < 4) {
      x = x * 10 + static_cast<unsigned>(v[i++] - '0');
      digits++;
    }
    if (!digits || digits > 3 || x > 255) return false;
    out[k] = static_cast<uint8_t>(x);
    if (k < 3 && (i >= v.size() || v[i++] != '.')) return false;
  }
  return i == v.size();
}

static const JsonField *lookup(const std::vector<JsonField> &in, const std::string &key) {
  for (const JsonField &f : in)
    if (f.key == key) return &f;
  return nullptr;
}

// Every key must be a field, the clear box of a password, a "..._set" flag of /api/config (ignored, so that the
// downloaded JSON can be posted back) or one of the form's own keys; at least one must name a setting.
static std::string checkKeys(const std::vector<JsonField> &in) {
  bool any = false;
  for (const JsonField &j : in) {
    if (j.key == "_form" || j.key == "protocol_was") continue;
    bool known = j.key == OFFSET_KEY;
    any = any || known;
    for (size_t i = 0; i < SETTINGS_NFIELDS && !known; i++) {
      const SettingsField &f = SETTINGS_FIELDS[i];
      if (j.key == f.name || (f.type == F_PASS && j.key == std::string(f.name) + "_clear")) known = any = true;
      else if (f.type == F_PASS && j.key == std::string(f.name) + "_set") known = true;
    }
    if (!known) return "unknown setting: " + j.key;
    if (j.type == J_NULL) return "bad value for " + j.key;
  }
  return any ? std::string() : std::string("no setting in the request");
}

// Read one submitted value into the record. F_IP is handled by the caller (an empty address depends on static_ip).
static std::string readField(Config &n, const SettingsField &f, const std::string &raw) {
  uint8_t *p = reinterpret_cast<uint8_t *>(&n) + f.off;
  // Outer blanks belong to passwords and network names; elsewhere they are typing slips.
  const bool asIs = f.type == F_PASS || !strcmp(f.name, "wifi_ssid") || !strcmp(f.name, "ap_ssid");
  const std::string v = asIs ? raw : trimmed(raw);
  const std::string bad = std::string("bad value for ") + f.name;
  long long x = 0;
  switch (f.type) {
    case F_STR:
    case F_PASS:
      if (v.size() >= f.size) return "too long: " + settingsFieldTitle(f);
      memset(p, 0, f.size);
      memcpy(p, v.c_str(), v.size());
      break;
    case F_BOOL: {
      const int b = readBool(v);
      if (b < 0) return bad;
      *p = static_cast<uint8_t>(b);
      break;
    }
    case F_PROTO: {
      // A number (the form) or the name (scripts).
      int id = -1;
      for (int i = PROTO_NONE; i <= PROTO_TCL; i++)
        if (lowered(v) == lowered(SETTINGS_PROTO_CHOICES[i]) || v == std::to_string(i)) id = i;
      if (id < 0) return "unknown protocol: " + v;
      if (id != PROTO_NONE) {
        n.protocol = static_cast<uint8_t>(id);
        n.proto_detected = 1;
      } else if (n.proto_detected == 1) {  // back to auto: the settled choice is forgotten
        n.protocol = PROTO_NONE;
        n.proto_detected = 0;
      }
      break;
    }
    case F_HAIER:
      // A number (the page) or the name (scripts).
      if (lowered(v) == lowered(SETTINGS_HAIER_CHOICES[0]) || v == "0") *p = 0;
      else if (lowered(v) == lowered(SETTINGS_HAIER_CHOICES[1]) || v == "1") *p = 1;
      else return "unknown Haier command set: " + v;
      break;
    case F_WEEKDAY: {
      // A number (the form) or the name (scripts).
      int day = -1;
      for (int d = 0; d < 7; d++)
        if (lowered(v) == lowered(SETTINGS_WEEKDAYS[d]) || v == std::to_string(d)) day = d;
      if (day < 0) return bad;
      *p = static_cast<uint8_t>(day);
      break;
    }
    case F_U8: case F_UARTMODE: case F_HLOFF:
      if (!readNumber(v, 0, 255, x)) return bad;
      *p = static_cast<uint8_t>(x);
      break;
    case F_I8PIN:
      if (!readNumber(v, -1, 127, x)) return bad;
      if (x != -1 && !pinAllowed(static_cast<int>(x))) return "pin not allowed: " + settingsFieldTitle(f);
      *reinterpret_cast<int8_t *>(p) = static_cast<int8_t>(x);
      break;
    case F_U16: {
      if (!readNumber(v, 0, 65535, x)) return bad;
      const uint16_t y = static_cast<uint16_t>(x);
      memcpy(p, &y, 2);
      break;
    }
    case F_U32: {
      if (!readNumber(v, 0, 0xFFFFFFFFLL, x)) return bad;
      const uint32_t y = static_cast<uint32_t>(x);
      memcpy(p, &y, 4);
      break;
    }
    case F_TZ:
      if (v.size() >= f.size || v.find('\0') != std::string::npos || !tzRuleValid(v.c_str())) return TZ_REFUSED;
      memset(p, 0, f.size);
      memcpy(p, v.c_str(), v.size());
      break;
    case F_IP:
      break;
  }
  return std::string();
}

// ---------------------------------------------------------------- checks across fields
// RFC 952 as the core states it (cores/esp8266/LwipIntf.cpp:138-166): at most 24 of a-z A-Z 0-9 '-', and no '-'
// at the end.
static bool hostnameOk(const char *h) {
  const size_t n = strlen(h);
  if (n == 0 || n > 24 || h[n - 1] == '-') return false;
  for (size_t i = 0; i < n; i++)
    if (!isalnum(static_cast<unsigned char>(h[i])) && h[i] != '-') return false;
  return true;
}

static uint32_t hostOrder(const uint8_t *a) {
  return (static_cast<uint32_t>(a[0]) << 24) | (static_cast<uint32_t>(a[1]) << 16) |
         (static_cast<uint32_t>(a[2]) << 8) | a[3];
}

static std::string checkStatic(const Config &n) {
  if (isZero(n.ip) || isZero(n.gateway) || isZero(n.netmask))
    return "static IP: IP address, gateway and netmask are needed";
  const uint32_t m = hostOrder(n.netmask), a = hostOrder(n.ip), g = hostOrder(n.gateway);
  const uint32_t inv = ~m;  // a netmask is ones followed by zeros
  if ((inv & (inv + 1)) != 0) return "static IP: invalid netmask";
  if ((a & ~m) == 0 || (a | m) == 0xFFFFFFFF) return "static IP: invalid address for this netmask";
  if ((a & m) != (g & m)) return "static IP: gateway must be in the same subnet as the address";
  return std::string();
}

// Rules that would reject a record stored earlier are applied only when the save changes the value, so that an
// unrelated setting can still be saved.
static std::string checkRecord(const Config &before, const Config &n) {
  if (!n.wifi_ssid[0] && before.wifi_ssid[0]) return "WiFi SSID must not be empty";
  if (!n.hostname[0]) return "hostname must not be empty";
  if (strcmp(n.hostname, before.hostname) && !hostnameOk(n.hostname))
    return "hostname: letters, digits and '-' only, 24 at most, not ending in '-'";
  const size_t apl = strlen(n.ap_pass);
  if (apl != 0 && (apl < 8 || apl > 63)) return "AP password must be empty or 8-63 characters";
  if (n.web_user[0] && !n.web_pass[0]) return "web password required when a web user is set";
  if (n.uart_mode > UART_SOFT) return "bad UART wiring";
  if (n.poll_ms < static_cast<uint32_t>(POLL_MIN) || n.poll_ms > static_cast<uint32_t>(POLL_MAX))
    return "poll period must be 1000-600000 ms";
  if (n.static_ip) {
    const std::string e = checkStatic(n);
    if (!e.empty()) return e;
  }
  if (n.reply_timeout_ms < REPLY_MIN || n.reply_timeout_ms > REPLY_MAX) return "reply timeout must be 100-5000 ms";
  if (n.packet_timeout_ms < PACKET_MIN || n.packet_timeout_ms > PACKET_MAX) return "frame timeout must be 50-1000 ms";
  if (n.hlouver_off_value != 0x20 && n.hlouver_off_value != 0xE0) return "louver off value must be 0x20 or 0xE0";
  if (n.clean_weekday > 6) return "self clean day must be 0-6";
  if (n.clean_hour > HOUR_MAX || n.clean_minute > MINUTE_MAX) return "self clean time must be 00:00-23:59";
  if (n.bridge_port < PORT_MIN || n.bridge_port == 80 || n.bridge_port == 8266)
    return "bridge port must not be 0, 80 or 8266";
  if (n.mqtt_enabled && !n.mqtt_host[0]) return "MQTT broker host required";
  if (n.mqtt_port < PORT_MIN) return "MQTT port must not be 0";
  // '+' and '#' are wildcards in topic filters and are not allowed in the names the dongle publishes to.
  if (strcmp(n.mqtt_prefix, before.mqtt_prefix) && strpbrk(n.mqtt_prefix, "+#"))
    return "base topic must not contain '+' or '#'";
  if (strcmp(n.mqtt_disc_prefix, before.mqtt_disc_prefix) && strpbrk(n.mqtt_disc_prefix, "+#"))
    return "discovery prefix must not contain '+' or '#'";
  if (n.mqtt_pass[0] && !n.mqtt_user[0] &&
      (strcmp(n.mqtt_pass, before.mqtt_pass) || strcmp(n.mqtt_user, before.mqtt_user)))
    return "MQTT password needs an MQTT user (clear the password, or enter a user)";
  // pins used by the selected UART wiring
  int urx = -1, utx = -1;
  switch (n.uart_mode) {
    case UART_HW0: utx = 1; urx = 3; break;
    case UART_HW0_SWAP: utx = 15; urx = 13; break;
    case UART_HW0_TX2: utx = 2; urx = 3; break;
    case UART_SOFT:
      utx = n.tx_pin; urx = n.rx_pin;
      if (!pinAllowed(urx) || urx == 16) return "software serial RX pin not allowed (GPIO16 has no interrupt)";
      if (utx != -1 && !pinAllowed(utx)) return "software serial TX pin not allowed";
      if (urx == utx) return "RX and TX pins must differ";
      break;
  }
  if (n.led_pin != -1 && (n.led_pin == urx || n.led_pin == utx))
    return "status LED GPIO" + std::to_string(n.led_pin) +
           " is used by this UART wiring: set Status LED to none or to another pin";
  if (n.button_pin != -1 && (n.button_pin == urx || n.button_pin == utx))
    return "button GPIO" + std::to_string(n.button_pin) +
           " is used by this UART wiring: set Button to none or to another pin";
  // The swapped UART starts on GPIO1 / GPIO3 and then moves: the core sets both to inputs (cores/esp8266/uart.cpp
  // uart_swap, :773-788), also when the port is opened again after the LED or button claimed them.
  if (n.uart_mode == UART_HW0_SWAP &&
      (n.uart_mode != before.uart_mode || n.led_pin != before.led_pin || n.button_pin != before.button_pin)) {
    if (n.led_pin == 1 || n.led_pin == 3)
      return "status LED GPIO" + std::to_string(n.led_pin) +
             " is taken over by the swapped UART: set Status LED to none or to another pin";
    if (n.button_pin == 1 || n.button_pin == 3)
      return "button GPIO" + std::to_string(n.button_pin) +
             " is taken over by the swapped UART: set Button to none or to another pin";
  }
  if (n.led_pin != -1 && n.led_pin == n.button_pin) return "LED and button pins must differ";
  if (n.button_pin == 15) return "GPIO15 cannot be the button pin (held low at boot, would read as pressed)";
  return std::string();
}

static bool changed(const Config &a, const Config &b, const SettingsField &f) {
  if (f.type == F_PROTO) return a.protocol != b.protocol || a.proto_detected != b.proto_detected;
  return memcmp(reinterpret_cast<const uint8_t *>(&a) + f.off, reinterpret_cast<const uint8_t *>(&b) + f.off,
                f.size) != 0;
}

SettingsResult settingsApply(const Config &before, Config &n, const std::vector<JsonField> &in, bool isForm,
                             const LiveNet &live) {
  SettingsResult r;
  r.error = checkKeys(in);
  if (!r.error.empty()) return r;

  // The addresses of the live lease, in the order ip, gateway, netmask, dns.
  uint8_t *const stored[4] = {n.ip, n.gateway, n.netmask, n.dns};
  const uint8_t *const leased[4] = {live.ip, live.gateway, live.netmask, live.dns};
  static const char *const ADDRESS_KEYS[4] = {"ip", "gateway", "netmask", "dns"};
  bool sent[4] = {false, false, false, false}, empty[4] = {false, false, false, false};

  for (size_t i = 0; i < SETTINGS_NFIELDS; i++) {
    const SettingsField &f = SETTINGS_FIELDS[i];
    uint8_t *p = reinterpret_cast<uint8_t *>(&n) + f.off;
    const JsonField *j = lookup(in, f.name);
    if (f.type == F_PASS) {
      const bool typed = j && !j->value.empty();  // empty = unchanged
      if (lookup(in, std::string(f.name) + "_clear")) {
        if (typed) {
          r.error = settingsFieldTitle(f) + ": enter a new password or tick clear, not both";
          return r;
        }
        memset(p, 0, f.size);
      } else if (typed) {
        r.error = readField(n, f, j->value);
      }
    } else if (f.type == F_BOOL && !j) {
      if (isForm) *p = 0;  // unchecked checkbox
    } else if (j) {
      if (f.type == F_PROTO) {
        // What the page showed is not a choice: a detection that ended meanwhile stays.
        const JsonField *was = lookup(in, "protocol_was");
        if (was && was->value == j->value) continue;
      }
      if (f.type == F_IP) {
        const std::string v = trimmed(j->value);
        for (int k = 0; k < 4; k++) {
          if (strcmp(f.name, ADDRESS_KEYS[k])) continue;
          sent[k] = true;
          empty[k] = v.empty();
          if (!v.empty() && !readAddress(v, stored[k])) r.error = "bad address: " + settingsFieldTitle(f);
        }
      } else {
        r.error = readField(n, f, j->value);
      }
    }
    if (!r.error.empty()) return r;
  }

  // The old name of the time setting (backups and scripts of earlier versions).
  const JsonField *offsetSent = lookup(in, OFFSET_KEY);
  if (offsetSent && !lookup(in, "time_zone")) {
    long long minutes = 0;
    if (!readNumber(trimmed(offsetSent->value), -32768, 32767, minutes)) {
      r.error = std::string("bad value for ") + OFFSET_KEY;
      return r;
    }
    if (minutes < TZ_MIN || minutes > TZ_MAX) {
      r.error = "UTC offset must be -720..840 minutes";
      return r;
    }
    tzFromOffset(static_cast<int16_t>(minutes), n.time_zone);
  }

  if (n.static_ip) {
    // Switching static addressing on: an address not typed (box empty or key not sent) is the one kept from an
    // earlier static setup, else the leased one. A stored set without an IP address is not a set. While static
    // stays on, an emptied box is zeroed here: checkStatic() then refuses the save for the IP address, gateway or
    // netmask, and an emptied DNS box takes the gateway (below).
    const bool switching = !before.static_ip;
    const bool noneStored = isZero(before.ip);
    for (int k = 0; k < 4; k++) {
      if (switching) {
        if ((!sent[k] || empty[k]) && live.valid && (noneStored || isZero(stored[k]))) memcpy(stored[k], leased[k], 4);
      } else if (empty[k]) {
        memset(stored[k], 0, 4);
      }
    }
    if (isZero(n.dns)) memcpy(n.dns, n.gateway, 4);  // without a server no name resolves
  } else {
    // On DHCP no address is stored, so one that was sent is refused instead of being dropped or kept unused. When
    // this request switches static off, the boxes may still hold the stored values: those change nothing.
    const uint8_t *const was[4] = {before.ip, before.gateway, before.netmask, before.dns};
    for (int k = 0; k < 4; k++) {
      if (sent[k] && !empty[k] && (!before.static_ip || memcmp(stored[k], was[k], 4))) {
        r.error = "Addresses need Fixed address on; otherwise the router's values are used.";
        return r;
      }
    }
  }

  // A renamed device keeps no copy of its old name as the base topic. A base topic changed in this same request is
  // what the user wants, whatever it says.
  if (strcmp(n.hostname, before.hostname) && !strcmp(before.mqtt_prefix, before.hostname) &&
      !strcmp(n.mqtt_prefix, before.mqtt_prefix))
    memset(n.mqtt_prefix, 0, sizeof(n.mqtt_prefix));

  r.error = checkRecord(before, n);
  if (!r.error.empty()) return r;

  // A schedule that was switched or moved, by its day, its time or the time zone, is in force anew from the
  // scheduler's next tick (cleansched.h).
  if (n.clean_enabled != before.clean_enabled || n.clean_weekday != before.clean_weekday ||
      n.clean_hour != before.clean_hour || n.clean_minute != before.clean_minute ||
      strcmp(n.time_zone, before.time_zone))
    n.clean_armed_since = 0;

  for (size_t i = 0; i < SETTINGS_NFIELDS; i++) {
    const SettingsField &f = SETTINGS_FIELDS[i];
    if (!changed(before, n, f)) continue;
    if (f.reboot) r.reboot = true;
    r.apply |= f.apply;
  }
  return r;
}

// ---------------------------------------------------------------- board pins
int8_t settingsBoardPin(uint8_t uartMode, int8_t pin) {
  return uartMode == UART_HW0_SWAP && (pin == 1 || pin == 3) ? -1 : pin;
}

std::vector<std::string> settingsIgnoredPinList(const Config &c) {
  std::vector<std::string> list;
  const int8_t pins[2] = {c.led_pin, c.button_pin};
  static const char *const NAMES[2] = {"status LED GPIO", "button GPIO"};
  for (int i = 0; i < 2; i++) {
    if (settingsBoardPin(c.uart_mode, pins[i]) == pins[i]) continue;
    list.push_back(NAMES[i] + std::to_string(pins[i]) + " ignored: the swapped UART takes over GPIO1 and GPIO3");
  }
  return list;
}

std::string settingsIgnoredPins(const Config &c) {
  std::string s;
  for (const std::string &p : settingsIgnoredPinList(c)) s += (s.empty() ? "" : "; ") + p;
  return s;
}

// ---------------------------------------------------------------- description of the fields
static std::string quoted(const std::string &s) { return "\"" + apiEscape(s) + "\""; }

std::string settingsConfigDocument(const Config &c) {
  std::string j = "{";
  j.reserve(1536);
  for (size_t i = 0; i < SETTINGS_NFIELDS; i++) {
    const SettingsField &f = SETTINGS_FIELDS[i];
    j += i ? "," : "";
    if (f.type == F_PASS) {
      const char *p = reinterpret_cast<const char *>(&c) + f.off;
      j += quoted(std::string(f.name) + "_set") + (p[0] ? ":true" : ":false");
      continue;
    }
    const std::string v = settingsValue(c, f);
    const bool text = f.type == F_STR || f.type == F_IP || f.type == F_TZ;
    j += quoted(f.name) + ":" + (text ? quoted(v) : v);
  }
  return j + "}";
}

std::string settingsDescribeGroups() {
  std::string j = "[";
  for (uint8_t g = 0; g < G_COUNT; g++) {
    const GroupText t = groupOf(g);
    j += std::string(g ? "," : "") + "[" + quoted(t.id) + "," + quoted(t.title) + "]";
  }
  return j + "]";
}

std::string settingsDescribeField(size_t i) {
  const SettingsField &f = SETTINGS_FIELDS[i];
  const FieldText t = textOf(f);
  const bool number = f.type == F_U8 || f.type == F_U16 || f.type == F_U32;
  const char *type = f.type == F_STR ? "text" : f.type == F_PASS ? "password" : f.type == F_BOOL ? "bool"
                     : f.type == F_IP ? "ip" : f.type == F_TZ ? "zone" : number ? "number" : "choice";
  std::string j = "{\"name\":" + quoted(f.name) + ",\"group\":" + quoted(groupOf(f.group).id) +
                  ",\"label\":" + quoted(t.label) + ",\"type\":\"" + type + "\",\"reboot\":" +
                  (f.reboot ? "true" : "false");
  if (t.help[0]) j += ",\"help\":" + quoted(t.help);
  if (t.unit[0]) j += ",\"unit\":" + quoted(t.unit);
  // The longest text the record holds: one byte of the buffer is the terminating zero.
  if (f.type == F_STR || f.type == F_PASS || f.type == F_TZ) j += ",\"maxlength\":" + std::to_string(f.size - 1);
  if (number) j += ",\"min\":" + std::to_string(f.min) + ",\"max\":" + std::to_string(f.max);
  int value;
  std::string label, options;
  if (f.type == F_TZ) {  // the values are rules, not numbers
    options.reserve(1536);
    std::string rule;
    for (size_t k = 0; tzChoice(k, rule, label); k++)
      options += std::string(k ? "," : "") + "[" + quoted(rule) + "," + quoted(label) + "]";
  }
  for (size_t k = 0; settingsOption(f, k, value, label); k++)
    options += std::string(k ? "," : "") + "[\"" + std::to_string(value) + "\"," + quoted(label) + "]";
  if (!options.empty()) j += ",\"options\":[" + options + "]";
  return j + "}";
}

std::string settingsDescribeTail(const Config &c, const LiveNet &live, const std::string &dns2, bool safeDefaults) {
  std::string j = "],\"live\":{\"ip\":" + quoted(settingsAddress(live.ip)) + ",\"gateway\":" +
                  quoted(settingsAddress(live.gateway)) + ",\"netmask\":" + quoted(settingsAddress(live.netmask)) +
                  ",\"dns\":" + quoted(settingsAddress(live.dns)) + ",\"dns2\":" + quoted(dns2) + "},\"stored\":{";
  bool first = true;
  for (size_t i = 0; i < SETTINGS_NFIELDS; i++) {
    const SettingsField &f = SETTINGS_FIELDS[i];
    if (f.type != F_IP) continue;
    j += std::string(first ? "" : ",") + quoted(f.name) + ":" + quoted(settingsStoredStatic(c, f));
    first = false;
  }
  j += "},\"pins_ignored\":[";
  const std::vector<std::string> pins = settingsIgnoredPinList(c);
  for (size_t i = 0; i < pins.size(); i++) j += (i ? "," : "") + quoted(pins[i]);
  return j + "],\"safe_defaults\":" + (safeDefaults ? "true" : "false") + "}";
}

// ---------------------------------------------------------------- raw frame request
static const char *readHexByte(const char *&p, uint8_t &out) {
  char *end = nullptr;
  const unsigned long v = strtoul(p, &end, 16);
  if (end == p || v > 0xFF || *p == '-' || *p == '+') return "bad hex";
  out = static_cast<uint8_t>(v);
  p = end;
  return nullptr;
}

const char *settingsParseRaw(const char *typeHex, const char *bodyHex, uint8_t &type, uint8_t *body, uint8_t &len) {
  const char *p = typeHex;
  while (*p == ' ') p++;
  if (!*p) return "type required";
  if (readHexByte(p, type)) return "bad type hex";
  while (*p == ' ') p++;
  if (*p) return "bad type hex";
  if (!type) return "type required";
  len = 0;
  p = bodyHex;
  for (;;) {
    while (*p == ' ' || *p == ',') p++;
    if (!*p) return nullptr;
    if (len >= RAW_BODY_MAX) return "body longer than 25 bytes";
    if (readHexByte(p, body[len])) return "bad body hex";
    if (*p && *p != ' ' && *p != ',') return "bad body hex";
    len++;
  }
}
