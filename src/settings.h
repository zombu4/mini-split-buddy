// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// settings.h - the settings fields of the settings page and /api/config: their table, how submitted values are read and
// checked, what a change needs (a reboot, or a restart of one service), and the description of the fields that the
// settings page builds itself from (GET /api/v1/settings). No network and no web server here, so the host tests
// compile it as it is (test/native/test_settings.cpp).
#pragma once
#include "api_core.h"
#include "config.h"
#include <string>
#include <vector>

// F_PROTO is the manual protocol choice (cfg.protocol with cfg.proto_detected), F_HAIER the Haier command set,
// F_WEEKDAY a day of the week (0 = Sunday), F_TZ a POSIX time zone rule (tzrule.h).
enum FieldType : uint8_t { F_STR, F_PASS, F_BOOL, F_U8, F_I8PIN, F_U16, F_U32, F_IP, F_UARTMODE, F_HLOFF,
                           F_PROTO, F_HAIER, F_WEEKDAY, F_TZ,
#ifdef MSB_TELEMETRY
                           F_AUTOOWN,  // a switch over Config::aux_auto_mark (auxAutoOwn())
#endif
};

// The sections of the settings page, in the order they are shown.
enum SettingsGroup : uint8_t { G_WIFI, G_NET, G_AP, G_UNIT, G_AUX, G_MQTT, G_BRIDGE, G_CLEAN, G_TIME, G_SEC, G_PINS,
                               G_COUNT };

// What has to be restarted when a field changed and the device does not reboot. Fields without a bit are read
// from cfg each time they are used.
static const uint8_t SET_APPLY_UART = 1;    // UART and protocol module
static const uint8_t SET_APPLY_BRIDGE = 2;  // raw TCP bridge
static const uint8_t SET_APPLY_MQTT = 4;
static const uint8_t SET_APPLY_PINS = 8;    // LED and button
static const uint8_t SET_APPLY_TIME = 16;   // time zone of the clock

struct SettingsField {
  const char *name;
  FieldType type;
  uint16_t off;
  uint8_t size;
  bool reboot;        // change takes effect after a reboot
  uint8_t apply;      // SET_APPLY_* bits
  SettingsGroup group;
  int32_t min, max;   // the accepted range of a number field (F_U8, F_U16, F_U32); 0, 0 for the others
};

extern const SettingsField SETTINGS_FIELDS[];  // in the order of the settings page, group by group
extern const size_t SETTINGS_NFIELDS;
extern const char *const SETTINGS_PROTO_CHOICES[];  // indexed by ProtoId, PROTO_NONE .. PROTO_TCL
extern const char *const SETTINGS_WEEKDAYS[];       // indexed by day of the week, 0 = Sunday
extern const char *const SETTINGS_HAIER_CHOICES[];  // indexed by cfg.haier_variant

// "<section title>: <label>" of a field, as error messages name it.
std::string settingsFieldTitle(const SettingsField &f);
// The i-th entry of the list a choice field (F_I8PIN, F_UARTMODE, F_HLOFF, F_PROTO, F_HAIER, F_WEEKDAY) offers:
// the value to submit and its name. false past the last one, and for a field that is not a choice.
bool settingsOption(const SettingsField &f, size_t i, int &value, std::string &label);

// The value of a field as the page and /api/config show it. Passwords, unset (0.0.0.0) addresses and, on DHCP, all
// address fields are "" (so that the downloaded JSON can be posted back).
std::string settingsValue(const Config &c, const SettingsField &f);
std::string settingsAddress(const uint8_t *a);  // dotted quad, "" for 0.0.0.0

// The address that switching static addressing on takes for an empty box of this field before the live lease: the
// one kept from an earlier static setup. "" if there is none (no stored IP address means no earlier static setup, so
// the compiled netmask does not count).
std::string settingsStoredStatic(const Config &c, const SettingsField &f);

// MQTT topic names in use: an empty base topic means the hostname, an empty discovery prefix "homeassistant".
const char *settingsMqttBase(const Config &c);
const char *settingsDiscoveryPrefix(const Config &c);

// The addresses the station interface has now (from DHCP), used when static addressing is switched on.
struct LiveNet {
  bool valid = false;  // the station is connected
  uint8_t ip[4] = {0, 0, 0, 0}, gateway[4] = {0, 0, 0, 0}, netmask[4] = {0, 0, 0, 0}, dns[4] = {0, 0, 0, 0};
};

// The document of GET /api/config: every field by name with settingsValue(), and for a password only whether one is
// stored, as "<name>_set".
std::string settingsConfigDocument(const Config &c);

// The document of GET /api/v1/settings is sent in pieces so that it never exists as one string: "{\"groups\":" +
// settingsDescribeGroups() + ",\"fields\":[", each settingsDescribeField() with commas between, and
// settingsDescribeTail(). Values and the "..._set" flags are in GET /api/config, not here.
std::string settingsDescribeGroups();
std::string settingsDescribeField(size_t i);
// Closes the field list and adds the addresses in use (dns2: the second DNS server, "" if there is none), the stored
// static addresses, the LED / button pins left alone and whether the compiled defaults are running.
std::string settingsDescribeTail(const Config &c, const LiveNet &live, const std::string &dns2, bool safeDefaults);

struct SettingsResult {
  std::string error;              // empty = accepted
  bool reboot = false;            // a changed field needs a reboot
  uint8_t apply = 0;              // SET_APPLY_* bits of the changed fields
};

// "tz_offset_min", the minutes ahead of UTC that earlier versions had instead of time_zone, is still taken and becomes
// the rule of that offset; beside time_zone it is ignored.
// Apply the submitted values to n, which starts as a copy of before. Fields that are not submitted stay as they are.
// isForm: the request carries every field as a form does, so a missing checkbox means off. Unknown keys and a request
// without any setting are refused. On an error n must not be saved.
// Addresses: they are stored only with static IP. An address sent while DHCP stays on is refused. Switching static IP
// on takes, for each address left empty, the stored one (settingsStoredStatic), else the live one. Switching it off
// keeps the stored ones; a different address sent with that is refused.
SettingsResult settingsApply(const Config &before, Config &n, const std::vector<JsonField> &in, bool isForm,
                             const LiveNet &live);

// The LED or button pin as the board code may use it, -1 if it must be left alone. Opening the swapped UART starts on
// GPIO1 / GPIO3 and then moves: the core sets both to inputs (cores/esp8266/uart.cpp:773-788), which would leave an
// LED there dead and a button there without its pull-up. A record stored by an earlier version can still name them.
int8_t settingsBoardPin(uint8_t uartMode, int8_t pin);
// Which of the record's LED and button pins are left alone for that reason, one entry per pin.
std::vector<std::string> settingsIgnoredPinList(const Config &c);
// The same as one line, entries separated by "; "; "" if none.
std::string settingsIgnoredPins(const Config &c);

// Type and body of POST /api/raw: hex bytes separated by blanks or commas. Returns nullptr and fills type, body
// (room for RAW_BODY_MAX) and len, or the reason for refusing them.
static const uint8_t RAW_BODY_MAX = 25;  // the longest body auxSendRaw() takes
const char *settingsParseRaw(const char *typeHex, const char *bodyHex, uint8_t &type, uint8_t *body, uint8_t &len);
