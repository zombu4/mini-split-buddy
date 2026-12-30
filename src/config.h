// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// config.h - persistent settings of the Mini Split Buddy firmware.
// Stored as one struct with a CRC32, in two copies of one 4 KB sector each, so that a power loss while one is
// erased and rewritten leaves the other. 1 MB / 64 KB FS layout (core tools/sdk/ld/eagle.flash.1m64.ld):
//   copy A  0xFB000  the EEPROM sector (_EEPROM_start, line 20): where firmware 1.0.2 and earlier keep the record
//   copy B  0xFA000  the last sector of the filesystem area (_FS_end 0xFB000, line 17); no filesystem is used here
// The last 16 KB of the 1 MB belong to the SDK (core_esp8266_main.cpp:468-469).
#pragma once
#include <Arduino.h>
#include <stddef.h>  // offsetof
#include <string.h>  // memcmp
#include "hal/uart_mode.h"  // UartMode

enum Parity : uint8_t { PAR_NONE = 0, PAR_EVEN = 1, PAR_ODD = 2 };

static const uint32_t CONFIG_MAGIC = 0xDE11AAC1;
static const uint16_t CONFIG_VERSION = 5;

struct Config {
  uint32_t magic;
  uint16_t version;
  uint16_t size;

  // network
  char wifi_ssid[33];
  char wifi_pass[65];
  char hostname[33];
  uint8_t static_ip;   // 0 = DHCP
  uint8_t ip[4], gateway[4], netmask[4], dns[4];
  char ap_ssid[33];    // empty = defaultDeviceName()
  char ap_pass[65];    // 8..63 chars, or empty for an open AP
  uint8_t ap_always;   // keep the AP on even when the station is connected
  char ntp_server[65];
  char time_zone[64];  // POSIX TZ rule (tzrule.h)

  // security
  char web_user[33];   // empty = no HTTP authentication
  char web_pass[65];
  char ota_pass[65];   // empty = ArduinoOTA without password

  // UART link to the AC. baud, data_bits, parity and stop_bits are kept for the stored layout only: each protocol
  // module opens the port with its own line settings.
  uint8_t uart_mode;   // UartMode
  int8_t rx_pin;       // used by UART_SOFT
  int8_t tx_pin;       // used by UART_SOFT
  uint32_t baud;
  uint8_t data_bits;   // 5..8
  uint8_t parity;      // Parity
  uint8_t stop_bits;   // 1 or 2
  uint8_t invert;      // inverted line levels

  // climate protocol on the AC link
  uint8_t protocol;       // ProtoId of the protocol in use; 0 = PROTO_NONE (none chosen yet)
  uint8_t proto_detected; // 1 = protocol is settled (found by detection or chosen by hand), 0 = detect it
  uint8_t haier_variant;  // Haier command set: 0 = smartAir2, 1 = hOn

  // AUX protocol engine
  uint8_t aux_enabled;
  uint8_t ping_reply;
  // Off switch of "Unit holds its own temperature in AUTO" (auxAutoOwn()). These are the three bytes that were padding
  // in version 5, so no record changes and every earlier one reads as on.
  uint8_t aux_auto_mark[3];
  uint32_t poll_ms;          // status poll period (small then big)
  uint16_t reply_timeout_ms; // per-request reply timeout
  uint16_t packet_timeout_ms;// a frame must complete within this time
  uint8_t display_inverted;
  uint8_t hlouver_off_value; // 0x20 (AUX) or 0xE0 (Rovex / Royal Clima)

  // raw TCP bridge
  uint8_t bridge_enabled;
  uint16_t bridge_port;
  uint8_t bridge_pause_engine;

  // MQTT / Home Assistant
  uint8_t mqtt_enabled;
  char mqtt_host[65];
  uint16_t mqtt_port;
  char mqtt_user[33];
  char mqtt_pass[65];
  char mqtt_prefix[33];      // base topic; empty = the hostname
  uint8_t mqtt_discovery;
  char mqtt_disc_prefix[33]; // e.g. "homeassistant"; empty = that

  // board
  int8_t led_pin;            // -1 = none
  uint8_t led_inverted;
  int8_t button_pin;         // -1 = none; hold 10 s = factory reset

  // weekly self clean (cleansched.h); acts only on a module with CAP_SELF_CLEAN
  uint8_t clean_enabled;
  uint8_t clean_weekday;     // 0 = Sunday .. 6 = Saturday
  uint8_t clean_hour;        // local time (time_zone)
  uint8_t clean_minute;
  uint16_t clean_sent_day;   // local day since 1970-01-01 of the last start sent, 0 = none; not a setting
  // UTC time (seconds since 1970) since when this schedule is in force, 0 = not yet; not a setting. Set by the
  // scheduler, cleared when the switch, day or time changes (settingsApply).
  uint32_t clean_armed_since;

  uint32_t crc;
};
static_assert(offsetof(Config, aux_auto_mark) == 565 && offsetof(Config, poll_ms) == 568 && sizeof(Config) == 836,
              "the stored layout");

// Config::aux_auto_mark holds this: set temperatures are sent to an AUX unit in auto. Anything else, the zeros of an
// earlier record among it: the unit holds its own and none is sent.
static const uint8_t AUX_AUTO_SEND[3] = {0x5A, 0xA5, 0x5A};
inline bool auxAutoOwn(const Config &c) { return memcmp(c.aux_auto_mark, AUX_AUTO_SEND, sizeof(AUX_AUTO_SEND)) != 0; }

// Frozen copy of the version-4 record, the one with a fixed UTC offset instead of a time zone. It is only read, to carry
// settings over; never change it.
struct ConfigV4 {
  uint32_t magic;
  uint16_t version;
  uint16_t size;
  char wifi_ssid[33];
  char wifi_pass[65];
  char hostname[33];
  uint8_t static_ip;
  uint8_t ip[4], gateway[4], netmask[4], dns[4];
  char ap_ssid[33];
  char ap_pass[65];
  uint8_t ap_always;
  char ntp_server[65];
  int16_t tz_offset_min;
  char web_user[33];
  char web_pass[65];
  char ota_pass[65];
  uint8_t uart_mode;
  int8_t rx_pin;
  int8_t tx_pin;
  uint32_t baud;
  uint8_t data_bits;
  uint8_t parity;
  uint8_t stop_bits;
  uint8_t invert;
  uint8_t protocol;
  uint8_t proto_detected;
  uint8_t haier_variant;
  uint8_t aux_enabled;
  uint8_t ping_reply;
  uint32_t poll_ms;
  uint16_t reply_timeout_ms;
  uint16_t packet_timeout_ms;
  uint8_t display_inverted;
  uint8_t hlouver_off_value;
  uint8_t bridge_enabled;
  uint16_t bridge_port;
  uint8_t bridge_pause_engine;
  uint8_t mqtt_enabled;
  char mqtt_host[65];
  uint16_t mqtt_port;
  char mqtt_user[33];
  char mqtt_pass[65];
  char mqtt_prefix[33];
  uint8_t mqtt_discovery;
  char mqtt_disc_prefix[33];
  int8_t led_pin;
  uint8_t led_inverted;
  int8_t button_pin;
  uint8_t clean_enabled;
  uint8_t clean_weekday;
  uint8_t clean_hour;
  uint8_t clean_minute;
  uint16_t clean_sent_day;
  uint32_t clean_armed_since;
  uint32_t crc;
};
static_assert(sizeof(ConfigV4) == 772 && offsetof(ConfigV4, crc) == 768, "version-4 layout changed");

// Frozen copy of the version-3 record, the one before the self clean fields. It is only read, to carry settings
// over; never change it.
struct ConfigV3 {
  uint32_t magic;
  uint16_t version;
  uint16_t size;
  char wifi_ssid[33];
  char wifi_pass[65];
  char hostname[33];
  uint8_t static_ip;
  uint8_t ip[4], gateway[4], netmask[4], dns[4];
  char ap_ssid[33];
  char ap_pass[65];
  uint8_t ap_always;
  char ntp_server[65];
  int16_t tz_offset_min;
  char web_user[33];
  char web_pass[65];
  char ota_pass[65];
  uint8_t uart_mode;
  int8_t rx_pin;
  int8_t tx_pin;
  uint32_t baud;
  uint8_t data_bits;
  uint8_t parity;
  uint8_t stop_bits;
  uint8_t invert;
  uint8_t protocol;
  uint8_t proto_detected;
  uint8_t haier_variant;
  uint8_t aux_enabled;
  uint8_t ping_reply;
  uint32_t poll_ms;
  uint16_t reply_timeout_ms;
  uint16_t packet_timeout_ms;
  uint8_t display_inverted;
  uint8_t hlouver_off_value;
  uint8_t bridge_enabled;
  uint16_t bridge_port;
  uint8_t bridge_pause_engine;
  uint8_t mqtt_enabled;
  char mqtt_host[65];
  uint16_t mqtt_port;
  char mqtt_user[33];
  char mqtt_pass[65];
  char mqtt_prefix[33];
  uint8_t mqtt_discovery;
  char mqtt_disc_prefix[33];
  int8_t led_pin;
  uint8_t led_inverted;
  int8_t button_pin;
  uint32_t crc;
};
static_assert(sizeof(ConfigV3) == 760 && offsetof(ConfigV3, crc) == 756, "version-3 layout changed");

// Frozen copy of the version-2 record written by firmware 1.0.2. It is only read, to carry settings over;
// never change it.
struct ConfigV2 {
  uint32_t magic;
  uint16_t version;
  uint16_t size;
  char wifi_ssid[33];
  char wifi_pass[65];
  char hostname[33];
  uint8_t static_ip;
  uint8_t ip[4], gateway[4], netmask[4], dns[4];
  char ap_ssid[33];
  char ap_pass[65];
  uint8_t ap_always;
  char ntp_server[65];
  int16_t tz_offset_min;
  char web_user[33];
  char web_pass[65];
  char ota_pass[65];
  uint8_t uart_mode;
  int8_t rx_pin;
  int8_t tx_pin;
  uint32_t baud;
  uint8_t data_bits;
  uint8_t parity;
  uint8_t stop_bits;
  uint8_t invert;
  uint8_t uart_detected;  // 1 = the stored wiring was detected or chosen by hand
  uint8_t aux_enabled;
  uint8_t ping_reply;
  uint32_t poll_ms;
  uint16_t reply_timeout_ms;
  uint16_t packet_timeout_ms;
  uint8_t display_inverted;
  uint8_t hlouver_off_value;
  uint8_t bridge_enabled;
  uint16_t bridge_port;
  uint8_t bridge_pause_engine;
  uint8_t mqtt_enabled;
  char mqtt_host[65];
  uint16_t mqtt_port;
  char mqtt_user[33];
  char mqtt_pass[65];
  char mqtt_prefix[33];
  uint8_t mqtt_discovery;
  char mqtt_disc_prefix[33];
  int8_t led_pin;
  uint8_t led_inverted;
  int8_t button_pin;
  uint32_t crc;
};
static_assert(sizeof(ConfigV2) == 756 && offsetof(ConfigV2, crc) == 752, "version-2 layout changed");
static_assert(offsetof(ConfigV2, wifi_ssid) == 8 && offsetof(ConfigV2, uart_mode) == 485 &&
                  offsetof(ConfigV2, baud) == 488 && offsetof(ConfigV2, poll_ms) == 500 &&
                  offsetof(ConfigV2, mqtt_host) == 516,
              "version-2 field offsets changed");

// Written directly after the record in each copy. It has its own CRC and is not part of the record, so the record
// keeps the layout older firmware reads and no field offset moves. It starts at the offset given by the size field of
// the record's header, so it is found behind a record of an earlier, smaller layout too.
struct ConfigTrailer {
  uint32_t magic;
  uint32_t seq;         // one more than the copy it supersedes; the first one written is 1
  uint32_t record_crc;  // the crc field of the record it belongs to
  // The crc field of the intact record that was in the other copy when this one was written, 0 = there was none.
  // Firmware 1.0.2 and earlier rewrite copy A without a trailer: a record of theirs with another crc than this one
  // was saved after this copy and counts instead of it.
  uint32_t other_crc;
  uint32_t crc;         // CRC32 of the four fields above
};
static const uint32_t CONFIG_TRAILER_MAGIC = 0xDE115E01;
// The first record version that is written with a trailer. Versions 2 and 3 were written without one.
static const uint16_t CONFIG_FIRST_TRAILER_VERSION = 4;

extern Config cfg;

void configDefaults(Config &c);
bool configLoad();            // false when defaults were used
// Converts a stored version-2, version-3 or version-4 record to the current layout. False (out untouched) if raw holds
// no intact one.
bool configMigrate(const uint8_t *raw, size_t len, Config &out);
bool configSave();            // cfg to flash
// The same for a change the firmware made itself (the detected protocol and the name it gives). After a factory reset
// in the 4 MB build such a save leaves the vault marked as holding nothing the user set (vault.h).
#ifdef MSB_LAYOUT_4M
bool configSaveOwn();
#else
inline bool configSaveOwn() { return configSave(); }
#endif
// Records the day of a sent self clean in live and in the stored record, whose other settings stay as they are. False
// if flash holds no intact record (nothing is written then) or the write failed; live has the day either way.
bool configStoreCleanSentDay(Config &live, uint16_t day);
// The same for the time since which the self clean schedule is in force.
bool configStoreCleanArmedSince(Config &live, uint32_t since);
// The stored record (an older one converted) without touching cfg; false if flash holds no intact one, and out
// is then not to be used. Used where cfg holds the compiled defaults (BOOT_SAFE_DEFAULTS).
bool configReadStored(Config &out);
#ifdef MSB_LAYOUT_4M
// The 4 MB layout's own two copies, and the two of the 1 MB layout; configReadStored() chooses among them and the
// vault (vault.h).
bool configReadPrimary(Config &out);
bool configReadOld(Config &out);
#elif defined(MSB_TRANSITION)
// The record of the 4 MB layout's two copies. They are above 1 MB, so the caller raises the chip size (flashwide.h).
// Nothing is written.
bool configReadNew(Config &out);
#endif
bool configWrite(Config &c);  // header and CRC filled in, written to flash
uint32_t configWriteCount();  // how many configWrite() calls (configSave included) succeeded since boot
// Write defaults to flash and erase the other copy. False if either failed.
bool configFactoryReset();
// While held, every write above fails without touching flash. Held from the start of a firmware upload.
void configHoldWrites(bool hold);
uint32_t configCrc(const Config &c);
uint32_t configCrcBytes(const uint8_t *p, size_t n);
String defaultDeviceName();   // "minisplitbuddy-<chip id>"
String defaultApSsid();       // same as defaultDeviceName()
