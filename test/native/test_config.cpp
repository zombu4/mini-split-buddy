// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of src/config.cpp: defaults, save/load, the two flash copies and the migration of older records, with
// src/vault.cpp linked as in the firmware.
// Built with NO_SITE_SECRETS so the site values of src/secrets.h do not take part.
// Build and run: sh test/native/run.sh
#include "build_defaults.h"
#include "config.h"
#include "tzrule.h"
#include "vault.h"

uint32_t fake_ms = 1000;
EspStub ESP;  // chip id 0x123456

static int fails = 0, checks = 0;
static void expect(bool ok, const char *what) { checks++; if (!ok) { fails++; printf("FAIL: %s\n", what); } }
static bool eq(const char *a, const char *b) { return strcmp(a, b) == 0; }

// The two settings sectors in the fake flash: copy A at the EEPROM sector, copy B the last one below _FS_end; the
// vault's two slots; and the two copies of the 1 MB layout, which are only read and erased.
static const uint32_t SECTOR_A = 0x3FB, SECTOR_B = 0x3EF, SLOT_A = 0x3F6, SLOT_B = 0x3F7;
static uint8_t *copyA() { return fakeFlash.mem + SECTOR_A * 4096; }
static uint8_t *copyB() { return fakeFlash.mem + SECTOR_B * 4096; }
static uint8_t *oldA() { return fakeFlash.mem + 0xFB * 4096; }
static uint8_t *oldB() { return fakeFlash.mem + 0xFA * 4096; }

// An erased chip that works, with the operation counts at zero.
static void blankFlash() {
  memset(fakeFlash.mem, 0xFF, sizeof(fakeFlash.mem));
  // Sector 0 holds the bootloader on a dongle and is never blank; the address check compares it (vault.cpp).
  for (int i = 0; i < 4096; i++) fakeFlash.mem[i] = static_cast<uint8_t>(i * 7);
  fakeFlash.erases = fakeFlash.writes = 0;
  fakeFlash.readFailSector = -1;
  fakeFlash.eraseFails = fakeFlash.writeFails = false;
  fakeFlash.writeLimit = -1;
}

static bool erased(const uint8_t *sector) {
  for (int i = 0; i < 4096; i++)
    if (sector[i] != 0xFF) return false;
  return true;
}

// The sequence number in the trailer of a current-version copy, -1 if it has none.
static long long seqOf(const uint8_t *sector) {
  ConfigTrailer t;
  memcpy(&t, sector + sizeof(Config), sizeof(t));
  return t.magic == CONFIG_TRAILER_MAGIC ? static_cast<long long>(t.seq) : -1;
}

// Puts a current-version record with its trailer into a sector, as a save with that sequence number leaves it.
static void putCopy(uint8_t *sector, const char *ssid, uint32_t seq, uint32_t otherCrc = 0) {
  Config c;
  configDefaults(c);
  strcpy(c.wifi_ssid, ssid);
  c.crc = configCrc(c);
  ConfigTrailer t = {CONFIG_TRAILER_MAGIC, seq, c.crc, otherCrc, 0};
  t.crc = configCrcBytes(reinterpret_cast<const uint8_t *>(&t), offsetof(ConfigTrailer, crc));
  memset(sector, 0xFF, 4096);
  memcpy(sector, &c, sizeof(c));
  memcpy(sector + sizeof(c), &t, sizeof(t));
}

static bool storedSsid(const char *ssid) {
  Config s;
  return configReadStored(s) && eq(s.wifi_ssid, ssid);
}

static bool saveSsid(const char *ssid) {
  strcpy(cfg.wifi_ssid, ssid);
  return configSave();
}

static void seal(ConfigV2 &o) {
  o.crc = configCrcBytes(reinterpret_cast<const uint8_t *>(&o), offsetof(ConfigV2, crc));
}

// A version-2 record as firmware 1.0.2 stores it, with every setting away from its default.
static ConfigV2 makeV2() {
  ConfigV2 o;
  memset(&o, 0, sizeof(o));
  o.magic = CONFIG_MAGIC;
  o.version = 2;
  o.size = sizeof(ConfigV2);
  strcpy(o.wifi_ssid, "net");
  strcpy(o.wifi_pass, "pw12345678");
  strcpy(o.hostname, "h1");
  o.static_ip = 1;
  for (int i = 0; i < 4; i++) { o.ip[i] = 1 + i; o.gateway[i] = 11 + i; o.netmask[i] = 21 + i; o.dns[i] = 31 + i; }
  strcpy(o.ap_ssid, "ap");
  strcpy(o.ap_pass, "appassword");
  o.ap_always = 1;
  strcpy(o.ntp_server, "ntp");
  o.tz_offset_min = -300;
  strcpy(o.web_user, "wu");
  strcpy(o.web_pass, "wp");
  strcpy(o.ota_pass, "op");
  o.uart_mode = UART_SOFT;
  o.rx_pin = 12;
  o.tx_pin = 14;
  o.baud = 9600;
  o.data_bits = 7;
  o.parity = PAR_ODD;
  o.stop_bits = 2;
  o.invert = 1;
  o.uart_detected = 1;
  o.aux_enabled = 0;
  o.ping_reply = 0;
  o.poll_ms = 9000;
  o.reply_timeout_ms = 600;
  o.packet_timeout_ms = 200;
  o.display_inverted = 1;
  o.hlouver_off_value = 0x20;
  o.bridge_enabled = 0;
  o.bridge_port = 4000;
  o.bridge_pause_engine = 0;
  o.mqtt_enabled = 1;
  strcpy(o.mqtt_host, "m");
  o.mqtt_port = 1884;
  strcpy(o.mqtt_user, "mu");
  strcpy(o.mqtt_pass, "mp");
  strcpy(o.mqtt_prefix, "pre");
  o.mqtt_discovery = 0;
  strcpy(o.mqtt_disc_prefix, "disc");
  o.led_pin = 5;
  o.led_inverted = 0;
  o.button_pin = 4;
  seal(o);
  return o;
}

static const uint8_t *bytes(const ConfigV2 &o) { return reinterpret_cast<const uint8_t *>(&o); }

static void migrate_v2_keeps_wifi() {
  ConfigV2 o = makeV2();
  Config c;
  expect(configMigrate(bytes(o), sizeof(o), c), "v2 record migrates");
  expect(eq(c.wifi_ssid, "net") && eq(c.wifi_pass, "pw12345678"), "wifi kept");
  expect(eq(c.hostname, "h1"), "hostname kept");
  expect(eq(c.mqtt_host, "m"), "mqtt host kept");
  expect(c.protocol == 0 /* PROTO_NONE */, "protocol none");
  expect(c.proto_detected == 0 && c.haier_variant == 0, "new fields at default");
  expect(c.version == CONFIG_VERSION && c.size == sizeof(Config) && c.magic == CONFIG_MAGIC, "current header");
  expect(c.crc == configCrc(c), "crc valid");
}

static void migrate_v2_keeps_every_setting() {
  ConfigV2 o = makeV2();
  Config c;
  expect(configMigrate(bytes(o), sizeof(o), c), "v2 record migrates");
  expect(c.static_ip == 1 && !memcmp(c.ip, o.ip, 4) && !memcmp(c.gateway, o.gateway, 4) &&
             !memcmp(c.netmask, o.netmask, 4) && !memcmp(c.dns, o.dns, 4), "static addresses");
  expect(eq(c.ap_ssid, "ap") && eq(c.ap_pass, "appassword") && c.ap_always == 1, "access point");
  expect(eq(c.ntp_server, "ntp") && eq(c.time_zone, "<-05>5"), "time");
  expect(eq(c.web_user, "wu") && eq(c.web_pass, "wp") && eq(c.ota_pass, "op"), "security");
  expect(c.uart_mode == UART_SOFT && c.rx_pin == 12 && c.tx_pin == 14, "wiring");
  expect(c.baud == 9600 && c.data_bits == 7 && c.parity == PAR_ODD && c.stop_bits == 2 && c.invert == 1,
         "line format");
  expect(c.aux_enabled == 0 && c.ping_reply == 0 && c.poll_ms == 9000 && c.reply_timeout_ms == 600 &&
             c.packet_timeout_ms == 200 && c.display_inverted == 1 && c.hlouver_off_value == 0x20, "aux engine");
  expect(c.bridge_enabled == 0 && c.bridge_port == 4000 && c.bridge_pause_engine == 0, "bridge");
  expect(c.mqtt_enabled == 1 && c.mqtt_port == 1884 && eq(c.mqtt_user, "mu") && eq(c.mqtt_pass, "mp") &&
             eq(c.mqtt_prefix, "pre") && c.mqtt_discovery == 0 && eq(c.mqtt_disc_prefix, "disc"), "mqtt");
  expect(c.led_pin == 5 && c.led_inverted == 0 && c.button_pin == 4, "board pins");
}

static void unproven_wiring_not_kept() {
  ConfigV2 o = makeV2();
  o.uart_detected = 0;
  seal(o);
  Config c;
  expect(configMigrate(bytes(o), sizeof(o), c), "v2 record migrates");
  expect(c.uart_mode == UART_HW0 && c.rx_pin == 3 && c.tx_pin == 1, "default wiring");
  expect(c.baud == 9600 && eq(c.wifi_ssid, "net"), "other settings kept");
}

static void bad_crc_rejected() {
  ConfigV2 o = makeV2();
  o.wifi_ssid[0] ^= 1;
  Config c;
  configDefaults(c);
  const uint32_t before = c.crc;
  expect(!configMigrate(bytes(o), sizeof(o), c), "flipped byte rejected");
  expect(c.crc == before && c.crc == configCrc(c), "output untouched");
}

static void foreign_records_rejected() {
  Config c;
  ConfigV2 o = makeV2();
  expect(!configMigrate(bytes(o), sizeof(o) - 1, c), "short buffer rejected");
  o.magic ^= 1;
  seal(o);
  expect(!configMigrate(bytes(o), sizeof(o), c), "wrong magic rejected");
  o = makeV2();
  o.version = 1;
  seal(o);
  expect(!configMigrate(bytes(o), sizeof(o), c), "wrong version rejected");
  o = makeV2();
  o.size = sizeof(ConfigV2) - 4;
  seal(o);
  expect(!configMigrate(bytes(o), sizeof(o), c), "wrong size rejected");
}

static void defaults_use_device_name() {
  Config c;
  configDefaults(c);
  expect(eq(DEFAULT_HOSTNAME, ""), "no compiled hostname without secrets.h");
  expect(eq(c.time_zone, "UTC0"), "UTC without secrets.h");
  expect(eq(defaultDeviceName().c_str(), "minisplitbuddy-123456"), "device name");
  expect(eq(defaultApSsid().c_str(), "minisplitbuddy-123456"), "access point name");
  expect(eq(c.hostname, "minisplitbuddy-123456"), "default hostname");
  expect(eq(c.mqtt_prefix, ""), "default mqtt prefix empty: the hostname is used");
  expect(c.protocol == 0 /* PROTO_NONE */ && c.proto_detected == 0 && c.haier_variant == 0, "protocol defaults");
  expect(c.uart_mode == UART_HW0 && c.tx_pin == 1 && c.rx_pin == 3, "default wiring");
}

static void load_migrates_without_writing(bool fromOld) {
  ConfigV2 o = makeV2();
  blankFlash();
  uint8_t *const at = fromOld ? oldA() : copyA();
  uint8_t *const first = fromOld ? copyA() : copyB();  // where the first save goes
  memcpy(at, &o, sizeof(o));
  expect(configLoad(), "v2 sector loads");
  expect(cfg.version == CONFIG_VERSION && eq(cfg.wifi_ssid, "net") && eq(cfg.mqtt_host, "m"), "loaded settings");
  expect(fakeFlash.writes == 0 && fakeFlash.erases == 0 && !memcmp(at, &o, sizeof(o)),
         "flash untouched by load");

  cfg.protocol = 2;
  cfg.proto_detected = 1;
  cfg.haier_variant = 1;
  expect(configSave(), "save");
  expect(!memcmp(at, &o, sizeof(o)) && seqOf(first) == 1 && vaultState() == VAULT_OK,
         "first save goes to the other sector, the old record stays");
  memset(&cfg, 0, sizeof(cfg));
  expect(configLoad(), "saved sector loads");
  expect(cfg.protocol == 2 && cfg.proto_detected == 1 && cfg.haier_variant == 1 && eq(cfg.wifi_ssid, "net"),
         "round trip");
}

static void seal(ConfigV4 &o) {
  o.crc = configCrcBytes(reinterpret_cast<const uint8_t *>(&o), offsetof(ConfigV4, crc));
}

// The version-4 record with the settings of c, its offset -300 as makeV2() has it.
static ConfigV4 makeV4(const Config &c) {
  ConfigV4 o;
  memset(&o, 0, sizeof(o));
  o.magic = CONFIG_MAGIC;
  o.version = 4;
  o.size = sizeof(ConfigV4);
#define SET(f) o.f = c.f
#define SET_BYTES(f) memcpy(o.f, c.f, sizeof(o.f))
  SET_BYTES(wifi_ssid); SET_BYTES(wifi_pass); SET_BYTES(hostname);
  SET(static_ip); SET_BYTES(ip); SET_BYTES(gateway); SET_BYTES(netmask); SET_BYTES(dns);
  SET_BYTES(ap_ssid); SET_BYTES(ap_pass); SET(ap_always); SET_BYTES(ntp_server);
  o.tz_offset_min = -300;
  SET_BYTES(web_user); SET_BYTES(web_pass); SET_BYTES(ota_pass);
  SET(uart_mode); SET(rx_pin); SET(tx_pin); SET(baud); SET(data_bits); SET(parity); SET(stop_bits); SET(invert);
  SET(protocol); SET(proto_detected); SET(haier_variant); SET(aux_enabled); SET(ping_reply); SET(poll_ms);
  SET(reply_timeout_ms); SET(packet_timeout_ms); SET(display_inverted); SET(hlouver_off_value);
  SET(bridge_enabled); SET(bridge_port); SET(bridge_pause_engine);
  SET(mqtt_enabled); SET_BYTES(mqtt_host); SET(mqtt_port); SET_BYTES(mqtt_user); SET_BYTES(mqtt_pass);
  SET_BYTES(mqtt_prefix); SET(mqtt_discovery); SET_BYTES(mqtt_disc_prefix);
  SET(led_pin); SET(led_inverted); SET(button_pin);
  SET(clean_enabled); SET(clean_weekday); SET(clean_hour); SET(clean_minute);
  SET(clean_sent_day); SET(clean_armed_since);
#undef SET
#undef SET_BYTES
  seal(o);
  return o;
}

// A version-4 record, sealed with its trailer as that version stores it: every setting is carried over, the self clean
// ones included, and the fixed offset becomes the rule of that offset.
static void migrate_v4_keeps_every_setting(bool fromOld) {
  static_assert(sizeof(ConfigV4) == 772 && offsetof(ConfigV4, crc) == 768, "version-4 layout");
  ConfigV2 v2 = makeV2();
  Config from;
  expect(configMigrate(bytes(v2), sizeof(v2), from), "source settings");
  from.protocol = 2;
  from.proto_detected = 1;
  from.haier_variant = 1;
  from.clean_enabled = 0;
  from.clean_weekday = 5;
  from.clean_hour = 22;
  from.clean_minute = 45;
  from.clean_sent_day = 20821;
  from.clean_armed_since = 1798945200;
  const ConfigV4 o = makeV4(from);

  blankFlash();
  ConfigTrailer t = {CONFIG_TRAILER_MAGIC, 7, o.crc, 0, 0};
  t.crc = configCrcBytes(reinterpret_cast<const uint8_t *>(&t), offsetof(ConfigTrailer, crc));
  uint8_t *const at = fromOld ? oldB() : copyB();
  memcpy(at, &o, sizeof(o));
  memcpy(at + sizeof(o), &t, sizeof(t));
  Config c;
  expect(configReadStored(c), "v4 sector loads");
  expect(fakeFlash.writes == 0 && fakeFlash.erases == 0, "flash untouched by load");
  expect(c.version == CONFIG_VERSION && c.size == sizeof(Config) && c.crc == configCrc(c), "current header");
  expect(eq(c.time_zone, "<-05>5"), "offset -300 as a rule");
  from.crc = c.crc;
  expect(!memcmp(&c, &from, sizeof(c)), "every setting kept");

  uint8_t before[4096];
  memcpy(before, at, sizeof(before));
  Config again;
  // From the other layout's copy, the save is the first one here.
  expect(configWrite(c) && configReadStored(again) && !memcmp(&again, &from, sizeof(again)) &&
             seqOf(copyA()) == (fromOld ? 1 : 8) && !memcmp(at, before, sizeof(before)),
         "saved as the current version into the other copy, the version-4 record left");

  // A stored offset of 0 is UTC, whatever zone a build has as its default; so is an offset out of range.
  const int16_t offsets[] = {0, 841, -721, 330};
  const char *const rules[] = {"UTC0", "UTC0", "UTC0", "<+0530>-5:30"};
  for (int i = 0; i < 4; i++) {
    ConfigV4 x = o;
    x.tz_offset_min = offsets[i];
    seal(x);
    expect(configMigrate(reinterpret_cast<const uint8_t *>(&x), sizeof(x), c) && eq(c.time_zone, rules[i]), rules[i]);
  }

  ConfigV4 bad = o;
  bad.wifi_ssid[0] ^= 1;
  expect(!configMigrate(reinterpret_cast<const uint8_t *>(&bad), sizeof(bad), c), "damaged v4 record rejected");
}

// A version-3 record: every field the two versions share is carried over, the self clean fields get their defaults.
static void migrate_v3_keeps_every_setting(bool fromOld) {
  ConfigV2 v2 = makeV2();
  Config from;
  expect(configMigrate(bytes(v2), sizeof(v2), from), "source settings");
  from.protocol = 3;
  from.proto_detected = 1;
  from.haier_variant = 1;

  // The version-3 layout is the version-4 one up to button_pin, followed by its CRC.
  const ConfigV4 v4 = makeV4(from);
  ConfigV3 o;
  memset(&o, 0, sizeof(o));
  static_assert(offsetof(ConfigV4, clean_enabled) == offsetof(ConfigV3, button_pin) + 1, "shared part");
  memcpy(&o, &v4, offsetof(ConfigV4, clean_enabled));
  o.version = 3;
  o.size = sizeof(ConfigV3);
  o.crc = configCrcBytes(reinterpret_cast<const uint8_t *>(&o), offsetof(ConfigV3, crc));

  blankFlash();
  uint8_t *const at = fromOld ? oldA() : copyA();
  uint8_t *const first = fromOld ? copyA() : copyB();
  memcpy(at, &o, sizeof(o));
  Config c;
  expect(configReadStored(c), "v3 sector loads");
  expect(fakeFlash.writes == 0 && fakeFlash.erases == 0, "flash untouched by load");
  expect(c.version == CONFIG_VERSION && c.size == sizeof(Config) && c.crc == configCrc(c), "current header");
  from.crc = c.crc;
  expect(!memcmp(&c, &from, sizeof(c)), "every setting kept, self clean at its defaults");
  expect(c.clean_enabled == 1 && c.clean_weekday == 0 && c.clean_hour == 3 && c.clean_minute == 0,
         "Sunday 03:00, on");
  expect(c.clean_sent_day == 0, "no start sent yet");
  expect(c.clean_armed_since == 0, "schedule not yet in force");

  Config again;
  expect(configWrite(c) && configReadStored(again) && !memcmp(&again, &from, sizeof(again)) && seqOf(first) == 1 &&
             !memcmp(at, &o, sizeof(o)),
         "saved as the current version into the other sector, every setting kept, the old record left");

  o.wifi_ssid[0] ^= 1;
  expect(!configMigrate(reinterpret_cast<const uint8_t *>(&o), sizeof(o), c), "damaged v3 record rejected");
}

static void blank_sector_gives_defaults() {
  blankFlash();
  expect(!configLoad(), "blank sector");
  expect(eq(cfg.hostname, "minisplitbuddy-123456") && cfg.wifi_ssid[0] == 0, "defaults in RAM");
}

// Safe mode with compiled defaults reads and writes the stored record beside cfg.
static void stored_record_beside_cfg() {
  blankFlash();
  configDefaults(cfg);
  strcpy(cfg.wifi_ssid, "home");
  expect(configSave() && vaultState() == VAULT_OK, "save, in the vault too");
  configDefaults(cfg);  // what BOOT_SAFE_DEFAULTS does
  Config s;
  expect(configReadStored(s) && eq(s.wifi_ssid, "home"), "stored record read");
  expect(cfg.wifi_ssid[0] == 0, "cfg untouched by the read");
  strcpy(s.hostname, "h2");
  expect(configWrite(s), "stored record written");
  expect(cfg.wifi_ssid[0] == 0, "cfg untouched by the write");
  Config again;
  expect(configReadStored(again) && eq(again.wifi_ssid, "home") && eq(again.hostname, "h2"), "both settings stored");
  expect(configFactoryReset(), "factory reset reports the write");
  expect(configReadStored(again) && again.wifi_ssid[0] == 0, "defaults stored");
  blankFlash();
  expect(!configReadStored(again), "blank sector holds no record");
}

// The date of a sent self clean goes into the stored record and changes nothing else there.
static void clean_sent_day_stored() {
  configDefaults(cfg);
  strcpy(cfg.wifi_ssid, "home");
  expect(configSave(), "save");
  strcpy(cfg.hostname, "unsaved");  // a change in RAM only must not reach flash with the date
  fakeFlash.writes = 0;
  expect(configStoreCleanSentDay(cfg, 20821) && cfg.clean_sent_day == 20821, "stored");
  // A save is one write of a copy and two of a vault slot, the magic last.
  expect(fakeFlash.writes == 3, "one copy and one vault slot written");
  Config s;
  expect(configReadStored(s) && s.clean_sent_day == 20821 && eq(s.wifi_ssid, "home") && !eq(s.hostname, "unsaved"),
         "date stored, settings kept");
  expect(configStoreCleanSentDay(cfg, 20821) && fakeFlash.writes == 3, "same date: no write");
  expect(configStoreCleanArmedSince(cfg, 1798945200) && cfg.clean_armed_since == 1798945200 && fakeFlash.writes == 6,
         "armed time stored with one save");
  expect(configReadStored(s) && s.clean_armed_since == 1798945200 && s.clean_sent_day == 20821 &&
             eq(s.wifi_ssid, "home") && !eq(s.hostname, "unsaved"),
         "armed time stored, settings kept");

  blankFlash();
  expect(!configStoreCleanSentDay(cfg, 20828) && fakeFlash.writes == 0 && cfg.clean_sent_day == 20828,
         "no stored record: nothing written");
}

// Saves alternate between the copies with a rising sequence number, the newest one counts, and no other sector of the
// chip is touched.
static void newest_copy_wins() {
  blankFlash();
  configDefaults(cfg);
  expect(saveSsid("one") && seqOf(copyA()) == 1 && erased(copyB()), "blank chip: first save in A");
  expect(saveSsid("two") && seqOf(copyB()) == 2 && seqOf(copyA()) == 1 && storedSsid("two"), "second save in B");
  expect(saveSsid("three") && seqOf(copyA()) == 3 && seqOf(copyB()) == 2 && storedSsid("three"), "third save in A");
  expect(fakeFlash.erases == 6 && fakeFlash.writes == 9, "each save: one copy and one vault slot");
  for (uint32_t s = 1; s < sizeof(fakeFlash.mem) / 4096; s++)
    if (s != SECTOR_A && s != SECTOR_B && s != SLOT_A && s != SLOT_B && !erased(fakeFlash.mem + s * 4096)) {
      expect(false, "nothing written outside the two copies and the two vault slots");
      break;
    }

  putCopy(copyA(), "older", 7);
  putCopy(copyB(), "newer", 8);
  expect(storedSsid("newer"), "B newer");
  putCopy(copyA(), "newest", 9);
  expect(storedSsid("newest"), "A newer");
}

// Power lost after the erase, or part way through the write: the save reports failure and the other copy loads. Done
// with the newest record in A (B is being written) and with it in B.
static void torn_write_keeps_the_other_copy() {
  for (int newestInB = 0; newestInB < 2; newestInB++) {
    const long limits[] = {-1, 0, 100, static_cast<long>(offsetof(Config, crc))};
    for (long limit : limits) {
      blankFlash();
      configDefaults(cfg);
      expect(saveSsid("first"), "save");
      if (newestInB) expect(saveSsid("second"), "save");
      const char *kept = newestInB ? "second" : "first";
      uint8_t *target = newestInB ? copyA() : copyB();
      uint8_t before[4096];
      memcpy(before, newestInB ? copyB() : copyA(), sizeof(before));
      if (limit < 0) fakeFlash.writeFails = true;
      else fakeFlash.writeLimit = limit;
      expect(!saveSsid("lost"), "torn save reports failure");
      expect(!memcmp(before, newestInB ? copyB() : copyA(), sizeof(before)), "the newest copy is not touched");
      expect(storedSsid(kept), "the previous settings load");
      fakeFlash.writeFails = false;
      fakeFlash.writeLimit = -1;
      expect(saveSsid("after") && storedSsid("after") && seqOf(target) > 0, "the next save repairs the torn copy");
    }
  }

  // The record arrived and the trailer did not: the copy with a trailer still counts, and the save failed.
  blankFlash();
  configDefaults(cfg);
  expect(saveSsid("first"), "save");
  fakeFlash.writeLimit = sizeof(Config);
  expect(!saveSsid("lost") && storedSsid("first"), "record without trailer does not supersede one with it");

  fakeFlash.writeLimit = -1;
  fakeFlash.eraseFails = true;
  expect(!saveSsid("lost") && storedSsid("first"), "failed erase: save fails, settings stay");
}

// The first save over a legacy record fails after the erase of B, part way through, or with only the record written:
// the legacy settings in A still load.
static void torn_first_save_keeps_the_legacy_record() {
  const ConfigV2 o = makeV2();
  const long limits[] = {-1, 0, 100, static_cast<long>(sizeof(Config))};
  for (long limit : limits) {
    blankFlash();
    memcpy(copyA(), &o, sizeof(o));
    expect(configLoad(), "legacy record loads");
    if (limit < 0) fakeFlash.writeFails = true;
    else fakeFlash.writeLimit = limit;
    expect(!saveSsid("lost"), "torn first save reports failure");
    expect(!memcmp(copyA(), &o, sizeof(o)) && storedSsid("net"), "the legacy settings load");
    fakeFlash.writeFails = false;
    fakeFlash.writeLimit = -1;
  }
}

// Writes a version-2 record into a sector as firmware 1.0.2 saves it: the sector erased, no trailer.
static void putV2(uint8_t *sector, const ConfigV2 &o) {
  memset(sector, 0xFF, 4096);
  memcpy(sector, &o, sizeof(o));
}

// Downgrade to 1.0.2, a save there, then this version again: what 1.0.2 saved counts, whichever copy held the newest
// record of this version before.
static void save_by_older_firmware_wins() {
  ConfigV2 older = makeV2();
  strcpy(older.wifi_ssid, "older-fw");
  seal(older);
  // What a factory reset of 1.0.2 leaves: a version-2 record with no network stored.
  ConfigV2 reset;
  memset(&reset, 0, sizeof(reset));
  reset.magic = CONFIG_MAGIC;
  reset.version = 2;
  reset.size = sizeof(ConfigV2);
  seal(reset);

  const ConfigV2 original = makeV2();
  for (int saves = 1; saves <= 3; saves++) {
    for (int wasReset = 0; wasReset < 2; wasReset++) {
      blankFlash();
      putV2(copyA(), original);
      expect(configLoad(), "legacy record loads");
      for (int i = 0; i < saves; i++) expect(saveSsid(i & 1 ? "even" : "odd"), "save");
      expect(storedSsid(saves & 1 ? "odd" : "even"), "after the upgrade this version's save counts");

      const ConfigV2 &o = wasReset ? reset : older;
      const char *ssid = wasReset ? "" : "older-fw";
      putV2(copyA(), o);
      expect(configLoad() && eq(cfg.wifi_ssid, ssid), "the record 1.0.2 saved counts");

      // A torn save keeps it, and the next save goes to B and leaves it in A.
      fakeFlash.writeLimit = sizeof(Config);
      expect(!saveSsid("lost") && storedSsid(ssid), "torn save keeps what 1.0.2 saved");
      fakeFlash.writeLimit = -1;
      expect(saveSsid("again") && seqOf(copyB()) == 1 && !memcmp(copyA(), &o, sizeof(o)) && storedSsid("again"),
             "the next save goes to B and counts");
    }
  }
}

// A record without a trailer beats one with a trailer only if it is not the one that copy saw, in either order.
static void older_record_ranked_by_what_the_other_copy_saw() {
  const ConfigV2 o = makeV2();
  for (int plainInB = 0; plainInB < 2; plainInB++) {
    uint8_t *plain = plainInB ? copyB() : copyA();
    uint8_t *sealed = plainInB ? copyA() : copyB();
    blankFlash();
    putV2(plain, o);
    putCopy(sealed, "sealed", 5, o.crc);
    expect(storedSsid("sealed"), "the record seen at that write stays superseded");
    putCopy(sealed, "sealed", 5, o.crc ^ 1);
    expect(storedSsid("net"), "another record was saved since");
    putCopy(sealed, "sealed", 5, 0);
    expect(storedSsid("net"), "no record was there at that write");
  }
}

static void damaged_copies() {
  blankFlash();
  putCopy(copyA(), "a", 1);
  putCopy(copyB(), "b", 2);
  copyB()[20] ^= 1;
  expect(storedSsid("a"), "damaged B: A loads");
  putCopy(copyB(), "b", 2);
  copyA()[20] ^= 1;
  expect(storedSsid("b"), "damaged A: B loads");
  copyB()[20] ^= 1;
  expect(!configLoad() && cfg.wifi_ssid[0] == 0, "both damaged: defaults");

  // A damaged trailer leaves an intact record, ranked below a copy with a trailer.
  putCopy(copyA(), "a", 1);
  putCopy(copyB(), "b", 2);
  copyB()[sizeof(Config) + offsetof(ConfigTrailer, seq)] ^= 1;
  expect(storedSsid("a"), "damaged trailer");
}

// The sequence number wraps from 0xFFFFFFFF to 0 and 0 is then the newer one.
static void sequence_wraps() {
  blankFlash();
  putCopy(copyA(), "last", 0xFFFFFFFF);
  putCopy(copyB(), "before", 0xFFFFFFFE);
  expect(storedSsid("last"), "highest number");
  configLoad();
  expect(saveSsid("wrapped") && seqOf(copyB()) == 0, "next number is 0, in the older copy");
  expect(storedSsid("wrapped"), "0 is newer than 0xFFFFFFFF");
  expect(saveSsid("then") && seqOf(copyA()) == 1 && storedSsid("then"), "and 1 newer than 0");
}

// A copy that cannot be read may be the newest one, so nothing is written; the other one is still read.
static void unreadable_copy_stops_writes() {
  for (uint32_t bad : {SECTOR_A, SECTOR_B}) {
    blankFlash();
    putCopy(copyA(), "a", 1);
    putCopy(copyB(), "b", 2);
    fakeFlash.readFailSector = bad;
    expect(storedSsid(bad == SECTOR_A ? "b" : "a"), "the readable copy loads");
    configDefaults(cfg);
    expect(!saveSsid("new") && !configFactoryReset() && fakeFlash.erases == 0 && fakeFlash.writes == 0,
           "nothing erased or written");
  }
  fakeFlash.readFailSector = -1;
}

// The factory reset leaves the defaults in one copy and the other erased.
static void factory_reset_erases_the_old_settings() {
  for (int saves = 1; saves <= 2; saves++) {
    blankFlash();
    configDefaults(cfg);
    expect(saveSsid("first"), "save");
    if (saves == 2) expect(saveSsid("second"), "save");
    expect(configFactoryReset(), "factory reset");
    expect(saves == 1 ? erased(copyA()) && seqOf(copyB()) == 2 : erased(copyB()) && seqOf(copyA()) == 3,
           "defaults in the other copy, the old one erased");
    expect(storedSsid(""), "defaults stored");
    Config vaulted;
    expect(vaultReadRecord(vaulted) && !vaulted.wifi_ssid[0], "defaults in the vault");
    expect(configFactoryReset() && storedSsid(""), "a second reset keeps them");
  }

  // The 1 MB layout's copies hold passwords too.
  blankFlash();
  const ConfigV2 o = makeV2();
  memcpy(oldA(), &o, sizeof(o));
  memcpy(oldB(), &o, sizeof(o));
  expect(configFactoryReset() && erased(oldA()) && erased(oldB()) && storedSsid(""), "the old copies are erased");

  // Power lost while writing the defaults: the old settings are still there.
  blankFlash();
  configDefaults(cfg);
  expect(saveSsid("first"), "save");
  fakeFlash.writeFails = true;
  expect(!configFactoryReset() && storedSsid("first"), "failed reset keeps the settings");
  fakeFlash.writeFails = false;
}

static void no_write_during_an_upload() {
  blankFlash();
  configDefaults(cfg);
  expect(saveSsid("kept"), "save");
  fakeFlash.erases = fakeFlash.writes = 0;
  configHoldWrites(true);
  expect(!saveSsid("new") && !configFactoryReset() && fakeFlash.erases == 0 && fakeFlash.writes == 0,
         "held: flash untouched");
  expect(storedSsid("kept"), "held: reading works");
  configHoldWrites(false);
  expect(saveSsid("new") && storedSsid("new"), "released");
}

// The off switch of "Unit holds its own temperature in AUTO" lives in the bytes that were padding: every earlier record
// reads as on, and only the whole pattern is off.
static void aux_auto_mark_stored() {
  configDefaults(cfg);
  expect(auxAutoOwn(cfg) && !cfg.aux_auto_mark[0] && !cfg.aux_auto_mark[1] && !cfg.aux_auto_mark[2],
         "auto: defaults are on");
  Config out;
  const ConfigV2 v2 = makeV2();
  expect(configMigrate(reinterpret_cast<const uint8_t *>(&v2), sizeof(v2), out) && auxAutoOwn(out), "auto: v2 on");
  ConfigV3 v3;
  memset(&v3, 0, sizeof(v3));
  v3.magic = CONFIG_MAGIC;
  v3.version = 3;
  v3.size = sizeof(v3);
  v3.crc = configCrcBytes(reinterpret_cast<const uint8_t *>(&v3), offsetof(ConfigV3, crc));
  memset(&out, 0xFF, sizeof(out));
  expect(configMigrate(reinterpret_cast<const uint8_t *>(&v3), sizeof(v3), out) && auxAutoOwn(out), "auto: v3 on");
  ConfigV4 v4;
  memset(&v4, 0, sizeof(v4));
  v4.magic = CONFIG_MAGIC;
  v4.version = 4;
  v4.size = sizeof(v4);
  seal(v4);
  memset(&out, 0xFF, sizeof(out));
  expect(configMigrate(reinterpret_cast<const uint8_t *>(&v4), sizeof(v4), out) && auxAutoOwn(out), "auto: v4 on");

  // A version 5 record with one byte of the pattern wrong, whichever it is, is on.
  for (int wrong = 0; wrong < 3; wrong++) {
    blankFlash();
    configDefaults(cfg);
    memcpy(cfg.aux_auto_mark, AUX_AUTO_SEND, 3);
    cfg.aux_auto_mark[wrong] ^= 1;
    expect(configSave(), "save");
    memset(&cfg, 0, sizeof(cfg));
    expect(configLoad() && auxAutoOwn(cfg), "auto: two bytes of three are on");
  }
  blankFlash();
  configDefaults(cfg);
  memcpy(cfg.aux_auto_mark, AUX_AUTO_SEND, 3);
  expect(configSave(), "save");
  memset(&cfg, 0, sizeof(cfg));
  expect(configLoad() && !auxAutoOwn(cfg), "auto: off survives save and load");
  expect(configFactoryReset() && configReadStored(out) && auxAutoOwn(out), "auto: a factory reset is on");
}

#ifdef MSB_TEST_SITE
// The compiled site values at their longest (run.sh), copied from flash into the record.
static void testSiteDefaults() {
  static_assert(sizeof(DEFAULT_WIFI_SSID) == sizeof(Config::wifi_ssid) &&
                    sizeof(DEFAULT_WIFI_PASS) == sizeof(Config::wifi_pass) - 1 &&
                    sizeof(DEFAULT_HOSTNAME) == sizeof(Config::hostname) &&
                    sizeof(DEFAULT_NTP_SERVER) == sizeof(Config::ntp_server) &&
                    sizeof(DEFAULT_TIME_ZONE) == sizeof(Config::time_zone),
                "the longest values");
  Config c;
  memset(&c, 0xFF, sizeof(c));
  configDefaults(c);
  expect(eq(c.wifi_ssid, DEFAULT_WIFI_SSID), "site: network name");
  expect(eq(c.wifi_pass, DEFAULT_WIFI_PASS), "site: password");
  expect(eq(c.hostname, DEFAULT_HOSTNAME), "site: host name");
  expect(eq(c.ntp_server, DEFAULT_NTP_SERVER), "site: time server");
  expect(eq(c.time_zone, tzRuleValid(DEFAULT_TIME_ZONE) ? DEFAULT_TIME_ZONE : "UTC0"), "site: time zone");
  expect(DEFAULT_TIME_ZONE[0] != 'A' || DEFAULT_TIME_ZONE[1] != 'A' || eq(c.time_zone, "UTC0"),
         "site: a refused rule gives UTC0");
  expect(DEFAULT_TIME_ZONE[1] == 'A' || eq(c.time_zone, DEFAULT_TIME_ZONE), "site: a good rule is taken");
  // The bytes behind each value are zero, as the record's CRC and the byte comparison of a save expect.
  Config d;
  memset(&d, 0, sizeof(d));
  configDefaults(d);
  expect(!memcmp(&c, &d, sizeof(c)) && c.crc == configCrc(c), "site: the same record every time");
}
#endif

int main() {
#ifdef MSB_TEST_SITE
  testSiteDefaults();
  printf("site defaults: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
#endif
  aux_auto_mark_stored();
  clean_sent_day_stored();
  migrate_v2_keeps_wifi();
  for (bool fromOld : {false, true}) {
    migrate_v3_keeps_every_setting(fromOld);
    migrate_v4_keeps_every_setting(fromOld);
    load_migrates_without_writing(fromOld);
  }
  stored_record_beside_cfg();
  migrate_v2_keeps_every_setting();
  unproven_wiring_not_kept();
  bad_crc_rejected();
  foreign_records_rejected();
  defaults_use_device_name();
  blank_sector_gives_defaults();
  newest_copy_wins();
  torn_write_keeps_the_other_copy();
  torn_first_save_keeps_the_legacy_record();
  save_by_older_firmware_wins();
  older_record_ranked_by_what_the_other_copy_saw();
  damaged_copies();
  sequence_wraps();
  unreadable_copy_stops_writes();
  factory_reset_erases_the_old_settings();
  no_write_during_an_upload();
  printf("%d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
