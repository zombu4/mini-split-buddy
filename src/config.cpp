// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// config.cpp - load, save and default the persistent settings (two flash copies, each with a CRC32).
#include "config.h"
#include "autoname.h"
#include "build_defaults.h"
#include "tzrule.h"
#include "vault.h"
#include "hal/board.h"
#include "hal/store.h"
#include "hal/sys.h"
#include <memory>

Config cfg;
static_assert(sizeof(Config::time_zone) == TZ_RULE_SIZE, "time zone buffer");

static void copyStr(char *dst, size_t n, const char *src) {
  strncpy(dst, src, n - 1);
  dst[n - 1] = 0;
}

uint32_t configCrcBytes(const uint8_t *p, size_t n) {
  // CRC-32 (IEEE, reflected, poly 0xEDB88320).
  uint32_t crc = 0xFFFFFFFF;
  for (size_t i = 0; i < n; i++) {
    crc ^= p[i];
    for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ (0xEDB88320 & (0 - (crc & 1)));
  }
  return ~crc;
}

uint32_t configCrc(const Config &c) {
  // every byte before the crc field
  return configCrcBytes(reinterpret_cast<const uint8_t *>(&c), offsetof(Config, crc));
}

String defaultDeviceName() {
  char buf[DEVICE_NAME_MAX];
  chipName(buf, "minisplitbuddy");
  return String(buf);
}

String defaultApSsid() { return defaultDeviceName(); }

// The compiled site values stay in flash: this file's constants are otherwise in RAM (tools/rodata_flash.py, KEPT), and
// their length is the builder's. They are copied into the record in RAM before any settings write.
static const char SITE_WIFI_SSID[] PROGMEM = DEFAULT_WIFI_SSID;
static const char SITE_WIFI_PASS[] PROGMEM = DEFAULT_WIFI_PASS;
static const char SITE_HOSTNAME[] PROGMEM = DEFAULT_HOSTNAME;
static const char SITE_NTP_SERVER[] PROGMEM = DEFAULT_NTP_SERVER;
static const char SITE_TIME_ZONE[] PROGMEM = DEFAULT_TIME_ZONE;

void configDefaults(Config &c) {
  memset(&c, 0, sizeof(c));
  c.magic = CONFIG_MAGIC;
  c.version = CONFIG_VERSION;
  c.size = sizeof(Config);

  // The record is zeroed: a copy that leaves the last byte is terminated.
  strncpy_P(c.wifi_ssid, SITE_WIFI_SSID, sizeof(c.wifi_ssid) - 1);
  strncpy_P(c.wifi_pass, SITE_WIFI_PASS, sizeof(c.wifi_pass) - 1);
  // An empty compiled hostname means the per-chip device name.
  if (pgm_read_byte(SITE_HOSTNAME)) strncpy_P(c.hostname, SITE_HOSTNAME, sizeof(c.hostname) - 1);
  else copyStr(c.hostname, sizeof(c.hostname), defaultDeviceName().c_str());
  c.static_ip = 0;
  c.netmask[0] = 255; c.netmask[1] = 255; c.netmask[2] = 255; c.netmask[3] = 0;
  c.ap_ssid[0] = 0;
  // WPA2 needs 8 characters or more. A stored record keeps the password it has.
  copyStr(c.ap_pass, sizeof(c.ap_pass), "minisplitbuddy");
  c.ap_always = 0;
  strncpy_P(c.ntp_server, SITE_NTP_SERVER, sizeof(c.ntp_server) - 1);
  // A compiled rule the check refuses would be ignored by the C library without notice: UTC0 instead.
  strncpy_P(c.time_zone, SITE_TIME_ZONE, sizeof(c.time_zone) - 1);
  if (!tzRuleValid(c.time_zone)) copyStr(c.time_zone, sizeof(c.time_zone), "UTC0");

  c.web_user[0] = 0;
  c.web_pass[0] = 0;
  c.ota_pass[0] = 0;

  // Live test 2026-12-26: the AC answers only at 4800 8E1 (AUX protocol).
  hal::board::uartDefaults(c);
  c.baud = 4800;
  c.data_bits = 8;
  c.parity = PAR_EVEN;
  c.stop_bits = 1;
  c.invert = 0;

  c.protocol = 0;  // 0 /* PROTO_NONE */
  c.proto_detected = 0;
  c.haier_variant = 0;  // smartAir2

  // AUX defaults: 20 01 every 4000 ms (0801bb26) and a reply timeout of 800 ms (0801b7cc), the figures of the Della's
  // factory module; whole packet within 150 ms (GrKoR aux_ac.h lines 124-134).
  c.aux_enabled = 1;
  c.ping_reply = 1;
  c.poll_ms = 4000;
  c.reply_timeout_ms = 800;
  c.packet_timeout_ms = 150;
  c.display_inverted = 0;
  c.hlouver_off_value = 0xE0;

  c.bridge_enabled = 1;
  c.bridge_port = 2323;
  c.bridge_pause_engine = 1;

  c.mqtt_enabled = 0;
  c.mqtt_port = 1883;
  c.mqtt_prefix[0] = 0;  // empty = the hostname, also after a rename
  c.mqtt_discovery = 1;
  copyStr(c.mqtt_disc_prefix, sizeof(c.mqtt_disc_prefix), "homeassistant");

  hal::board::pinDefaults(c);

  // Weekly self clean: Sunday 03:00 local time, on. Only a module with CAP_SELF_CLEAN is ever told to clean.
  c.clean_enabled = 1;
  c.clean_weekday = 0;
  c.clean_hour = 3;
  c.clean_minute = 0;

  c.crc = configCrc(c);
}

// The record at the start of raw if it is an intact one of version v with layout Old, else nullptr. It is read into the
// heap: with more than one old layout these records are too large for the stack of the ESP8266.
template <class Old> static std::unique_ptr<Old> takeRecord(const uint8_t *raw, size_t len, uint16_t v) {
  if (len < sizeof(Old)) return nullptr;
  std::unique_ptr<Old> o(new Old);
  memcpy(o.get(), raw, sizeof(Old));
  if (o->magic != CONFIG_MAGIC || o->version != v || o->size != sizeof(Old) ||
      o->crc != configCrcBytes(raw, offsetof(Old, crc)))
    return nullptr;
  return o;
}

#define KEEP(f) out.f = o.f
#define KEEP_BYTES(f) memcpy(out.f, o.f, sizeof(out.f))

// The settings that versions 2, 3 and 4 all hold, the UART wiring apart. Their fixed UTC offset becomes the rule of
// that offset, whatever zone the build has as its default.
template <class Old> static void keepShared(Config &out, const Old &o) {
  KEEP_BYTES(wifi_ssid); KEEP_BYTES(wifi_pass); KEEP_BYTES(hostname);
  KEEP(static_ip); KEEP_BYTES(ip); KEEP_BYTES(gateway); KEEP_BYTES(netmask); KEEP_BYTES(dns);
  KEEP_BYTES(ap_ssid); KEEP_BYTES(ap_pass); KEEP(ap_always);
  KEEP_BYTES(ntp_server); tzFromOffset(o.tz_offset_min, out.time_zone);
  KEEP_BYTES(web_user); KEEP_BYTES(web_pass); KEEP_BYTES(ota_pass);
  KEEP(baud); KEEP(data_bits); KEEP(parity); KEEP(stop_bits); KEEP(invert);
  KEEP(aux_enabled); KEEP(ping_reply); KEEP(poll_ms); KEEP(reply_timeout_ms); KEEP(packet_timeout_ms);
  KEEP(display_inverted); KEEP(hlouver_off_value);
  KEEP(bridge_enabled); KEEP(bridge_port); KEEP(bridge_pause_engine);
  KEEP(mqtt_enabled); KEEP_BYTES(mqtt_host); KEEP(mqtt_port); KEEP_BYTES(mqtt_user); KEEP_BYTES(mqtt_pass);
  KEEP_BYTES(mqtt_prefix); KEEP(mqtt_discovery); KEEP_BYTES(mqtt_disc_prefix);
  KEEP(led_pin); KEEP(led_inverted); KEEP(button_pin);
}

bool configMigrate(const uint8_t *raw, size_t len, Config &out) {
  if (const auto v4 = takeRecord<ConfigV4>(raw, len, 4)) {
    const ConfigV4 &o = *v4;
    configDefaults(out);
    keepShared(out, o);
    KEEP(uart_mode); KEEP(rx_pin); KEEP(tx_pin);
    KEEP(protocol); KEEP(proto_detected); KEEP(haier_variant);
    KEEP(clean_enabled); KEEP(clean_weekday); KEEP(clean_hour); KEEP(clean_minute);
    KEEP(clean_sent_day); KEEP(clean_armed_since);
    out.crc = configCrc(out);
    return true;
  }

  if (const auto v3 = takeRecord<ConfigV3>(raw, len, 3)) {
    const ConfigV3 &o = *v3;
    configDefaults(out);  // gives the self clean fields their defaults
    keepShared(out, o);
    KEEP(uart_mode); KEEP(rx_pin); KEEP(tx_pin);
    KEEP(protocol); KEEP(proto_detected); KEEP(haier_variant);
    out.crc = configCrc(out);
    return true;
  }

  const auto v2 = takeRecord<ConfigV2>(raw, len, 2);
  if (!v2) return false;
  const ConfigV2 &o = *v2;
  configDefaults(out);  // gives the fields that are new since version 2 their defaults
  keepShared(out, o);
  // With uart_detected 0 the stored wiring was neither proven nor chosen by hand (it can be a candidate the
  // wiring search was still trying), so the default wiring applies.
  if (o.uart_detected) {
    KEEP(uart_mode); KEEP(rx_pin); KEEP(tx_pin);
  }
  out.crc = configCrc(out);
  return true;
}
#undef KEEP
#undef KEEP_BYTES

// ---------------------------------------------------------------- the two copies in flash
// Where each copy is, and the calls that read, erase and write them, are the platform's (hal/store.h).

// What one copy holds when read: the record, then its trailer (for a smaller record layout the trailer starts
// earlier, at the record's size; examine reads it there).
struct Slot {
  Config record;
  ConfigTrailer trailer;
};
// The store takes only word-aligned lengths (hal/store.h).
static_assert(offsetof(Slot, trailer) == sizeof(Config) && sizeof(Slot) % 4 == 0 &&
                  sizeof(Slot) <= hal::store::SECTOR_SIZE,
              "copy layout");

static bool writesHeld = false;

void configHoldWrites(bool hold) { writesHeld = hold; }

static bool otherLayout = false;  // the reads go to the other flash layout's copies

static uint32_t copyOffset(int copy) {
  if (otherLayout) return hal::store::otherCopyOffset(copy);
  return hal::store::copyOffset(copy);
}

static bool readSlot(int copy, Slot &s) {
  return hal::store::read(copyOffset(copy), reinterpret_cast<uint32_t *>(&s), sizeof(s));
}

// True if s starts with an intact record of a version this firmware reads; crc is then that record's crc field.
static bool recordIntact(const Slot &s, uint32_t &crc) {
  // A new CONFIG_VERSION needs its own case below for the layout it replaces, or stored settings are not read.
  static_assert(CONFIG_VERSION == 5, "keep a case for every stored layout");
  static_assert(sizeof(Config) >= sizeof(ConfigV4) && sizeof(Config) >= sizeof(ConfigV3) &&
                    sizeof(Config) >= sizeof(ConfigV2),
                "older record larger");
  // magic, version and size are at the same place in every version.
  size_t size, crcAt;
  switch (s.record.version) {
    case 2: size = sizeof(ConfigV2); crcAt = offsetof(ConfigV2, crc); break;
    case 3: size = sizeof(ConfigV3); crcAt = offsetof(ConfigV3, crc); break;
    case 4: size = sizeof(ConfigV4); crcAt = offsetof(ConfigV4, crc); break;
    case CONFIG_VERSION: size = sizeof(Config); crcAt = offsetof(Config, crc); break;
    default: return false;
  }
  if (s.record.magic != CONFIG_MAGIC || s.record.size != size) return false;
  const uint8_t *raw = reinterpret_cast<const uint8_t *>(&s);
  memcpy(&crc, raw + crcAt, sizeof(crc));
  return crc == configCrcBytes(raw, crcAt);
}

static uint32_t trailerCrc(const ConfigTrailer &t) {
  return configCrcBytes(reinterpret_cast<const uint8_t *>(&t), offsetof(ConfigTrailer, crc));
}

// What the ranking needs to know about one copy. The fields after intact are set only for an intact record.
struct Copy {
  bool intact;
  bool sealed;         // the record has its trailer; seq and other_crc are from it, else 0
  uint16_t version;    // of the record
  uint32_t crc;        // the record's crc field
  uint32_t seq;
  uint32_t other_crc;
};

// Fills c from what s holds. The trailer is looked for at the size in the record's header (recordIntact has checked
// it to be the size of that version, at most sizeof(Config)).
static void examine(const Slot &s, Copy &c) {
  c = {false, false, 0, 0, 0, 0};
  if (!recordIntact(s, c.crc)) return;
  c.intact = true;
  c.version = s.record.version;
  if (c.version < CONFIG_FIRST_TRAILER_VERSION) return;
  ConfigTrailer t;
  memcpy(&t, reinterpret_cast<const uint8_t *>(&s) + s.record.size, sizeof(t));
  if (t.magic != CONFIG_TRAILER_MAGIC || t.record_crc != c.crc || t.crc != trailerCrc(t)) return;
  c.sealed = true;
  c.seq = t.seq;
  c.other_crc = t.other_crc;
}

// True if plain, a record without a trailer, was saved by older firmware after sealed was written: it is of a version
// that firmware writes and it is not the record sealed saw in the other copy. A torn write of this firmware leaves
// its own version, so it never passes.
static bool savedByOlder(const Copy &plain, const Copy &sealed) {
  return plain.version < CONFIG_FIRST_TRAILER_VERSION && plain.crc != sealed.other_crc;
}

// True if the record in copy B counts instead of the one in copy A. Of two with a trailer the later sequence number
// wins, compared as a signed difference so that it stays right when the number wraps. A record with a trailer beats
// one without, unless older firmware saved that one afterwards. Of two without, copy A counts.
static bool newerInB(const Copy &a, const Copy &b) {
  if (!b.intact) return false;
  if (!a.intact) return true;
  if (a.sealed && b.sealed) return (int32_t)(b.seq - a.seq) > 0;
  if (a.sealed) return savedByOlder(b, a);
  if (b.sealed) return !savedByOlder(a, b);
  return false;
}

// The copy that counts: copy is -1 if neither holds an intact record. seq is 0 for a record without a trailer, crc
// is its record's crc field (0 with copy -1).
struct Newest {
  int copy;
  uint32_t seq;
  uint32_t crc;
};

// Picks the newest intact record, using s as the read buffer. False if a copy could not be read: n then covers the
// other one, which is enough to read settings but not to decide where to write.
static bool findNewest(Slot &s, Newest &n) {
  Copy found[2] = {};
  bool allRead = true;
  const int copies = hal::store::hasCopyB() ? 2 : 1;
  for (int i = 0; i < copies; i++) {
    if (readSlot(i, s))
      examine(s, found[i]);
    else
      allRead = false;
  }
  const int best = newerInB(found[0], found[1]) ? 1 : 0;
  if (found[best].intact)
    n = {best, found[best].seq, found[best].crc};
  else
    n = {-1, 0, 0};
  return allRead;
}

// Makes the record c (header and CRC filled in) the newest one in flash and returns the copy that holds it, or -1.
// The copy with the newest record is never the one erased, so an intact record is in flash at every moment.
static int storeRecord(const Config &c) {
  if (writesHeld || !hal::store::hasCopyB()) return -1;
  std::unique_ptr<Slot> read(new Slot);  // on the heap, as below: too large for the stack of the ESP8266
  Newest n;
  if (!findNewest(*read, n)) return -1;
  if (n.copy >= 0) {
    if (!readSlot(n.copy, *read)) return -1;
    if (!memcmp(&read->record, &c, sizeof(c))) return n.copy;  // stored already: no flash wear
  }

  std::unique_ptr<Slot> image(new Slot);
  memcpy(&image->record, &c, sizeof(c));  // with the padding bytes, which the CRC covers
  image->trailer.magic = CONFIG_TRAILER_MAGIC;
  image->trailer.seq = n.seq + 1;
  image->trailer.record_crc = c.crc;
  image->trailer.other_crc = n.crc;  // the target is the other copy of n.copy, so this is what stays beside it
  image->trailer.crc = trailerCrc(image->trailer);

  const int target = n.copy == 0 ? 1 : 0;
  const uint32_t offset = copyOffset(target);
  if (!hal::store::erase(offset)) return -1;
  if (!hal::store::write(offset, reinterpret_cast<uint32_t *>(image.get()), sizeof(Slot))) return -1;
  // Saved only if it reads back as written.
  if (!readSlot(target, *read) || memcmp(read.get(), image.get(), sizeof(Slot))) return -1;
  return target;
}

bool configReadPrimary(Config &out) {
  std::unique_ptr<Slot> s(new Slot);
  Newest n;
  findNewest(*s, n);  // a copy that cannot be read does not hide the other one
  uint32_t crc;
  if (n.copy < 0 || !readSlot(n.copy, *s) || !recordIntact(*s, crc)) return false;
  if (s->record.version == CONFIG_VERSION) {
    memcpy(&out, &s->record, sizeof(out));
    return true;
  }
  // An older record is converted in RAM only; flash changes at the next save.
  return configMigrate(reinterpret_cast<const uint8_t *>(s.get()), sizeof(s->record), out);
}

bool configReadOld(Config &out) {
  otherLayout = true;
  const bool ok = configReadPrimary(out);
  otherLayout = false;
  return ok;
}

bool configReadStored(Config &out) { return vaultChoose(out); }

const char *configOtaPassword(const Config &c) {
  if (c.ota_pass[0]) return c.ota_pass;
  return c.web_user[0] ? c.web_pass : "";
}

bool configLoad() {
  bool ok = configReadStored(cfg);
  if (!ok) configDefaults(cfg);
  return ok;
}

static uint32_t writeCount = 0;  // see configWriteCount()
static bool ownWrite = false;  // the save in progress is the firmware's own (configSaveOwn, the self clean's dates)

bool configWrite(Config &c) {
  c.magic = CONFIG_MAGIC;
  c.version = CONFIG_VERSION;
  c.size = sizeof(Config);
  c.crc = configCrc(c);
  // With a vault that cannot be read and no copy, a copy written now would be taken at the next boot and go over the
  // vault. Only a factory reset (which does not come through here) writes then.
  if (vaultHeld()) return false;
  if (storeRecord(c) < 0) return false;
  writeCount++;
  vaultStored(c, false, ownWrite);
  return true;
}

uint32_t configWriteCount() { return writeCount; }

bool configSave() { return configWrite(cfg); }

bool configSaveOwn() {
  ownWrite = true;
  const bool ok = configSave();
  ownWrite = false;
  return ok;
}

// Sets one field in live and in the stored record; the other stored settings stay as they are.
template <class T> static bool storeField(Config &live, T Config::*field, T value) {
  live.*field = value;
  std::unique_ptr<Config> stored(new Config);  // on the heap: too large for the stack of the ESP8266
  if (!configReadStored(*stored)) return false;
  (*stored).*field = value;
  ownWrite = true;
  const bool ok = configWrite(*stored);
  ownWrite = false;
  return ok;
}

bool configStoreCleanSentDay(Config &live, uint16_t day) { return storeField(live, &Config::clean_sent_day, day); }

bool configStoreCleanArmedSince(Config &live, uint32_t since) {
  return storeField(live, &Config::clean_armed_since, since);
}

// The defaults are written first and the old settings erased after, so a power loss in between leaves one of the two.
bool configFactoryReset() {
  configDefaults(cfg);
  const int copy = storeRecord(cfg);
  if (copy < 0 || !hal::store::erase(copyOffset(1 - copy))) return false;
  // The vault first, so that the old copies, still in flash if power is lost here, are not taken as newer.
  vaultStored(cfg, true);
  const bool vaulted = vaultState() == VAULT_OK;  // else a slot may still hold the earlier passwords
  // The 1 MB layout's copies hold passwords too. A sketch that reaches them has destroyed them already.
  if (hal::sys::sketchSize() <= hal::store::otherCopyOffset(1))
    for (int i = 0; i < 2; i++)
      if (!hal::store::erase(hal::store::otherCopyOffset(i))) return false;
  return vaulted;
}
