// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of src/settings.cpp: reading and checking the settings of the form and /api/config, and the raw
// frame request. Addresses are from the documentation ranges of RFC 5737.
// Build and run: sh test/native/run.sh
#include "api_core.h"
#include "autoname.h"
#include <cctype>
#include <map>
#include "acuart.h"
#include "settings.h"
#include "tzrule.h"

uint32_t fake_ms = 1000;
EspStub ESP;

static int fails = 0, checks = 0;
static void expect(bool ok, const char *what) { checks++; if (!ok) { fails++; printf("FAIL: %s\n", what); } }
static bool addr(const uint8_t *a, const char *s) { return settingsAddress(a) == s; }
static bool has(const std::string &s, const std::string &part) { return s.find(part) != std::string::npos; }
static void set(uint8_t *a, uint8_t b0, uint8_t b1, uint8_t b2, uint8_t b3) { a[0] = b0; a[1] = b1; a[2] = b2; a[3] = b3; }

static Config base() {
  Config c;
  configDefaults(c);
  strcpy(c.wifi_ssid, "net");
  return c;
}

static LiveNet lease() {
  LiveNet l;
  l.valid = true;
  set(l.ip, 192, 0, 2, 50);
  set(l.gateway, 192, 0, 2, 1);
  set(l.netmask, 255, 255, 255, 0);
  set(l.dns, 192, 0, 2, 53);
  return l;
}

typedef std::vector<std::pair<std::string, std::string>> Pairs;
static std::vector<JsonField> fields(const Pairs &p) {
  std::vector<JsonField> v;
  for (const auto &x : p) v.push_back(JsonField{x.first, J_TEXT, x.second});
  return v;
}

static SettingsResult apply(const Config &before, Config &n, const Pairs &p, bool form = false,
                            const LiveNet &live = lease()) {
  n = before;
  return settingsApply(before, n, fields(p), form, live);
}

// Every field as the settings page posts it: the values shown, ticked checkboxes only, address boxes empty on DHCP.
static Pairs page(const Config &c) {
  Pairs p = {{"_form", "1"}};
  for (size_t i = 0; i < SETTINGS_NFIELDS; i++) {
    const SettingsField &f = SETTINGS_FIELDS[i];
    std::string v = settingsValue(c, f);
    if (f.type == F_BOOL && v != "1") continue;
    if (f.type == F_IP && !c.static_ip) v.clear();
    p.push_back({f.name, v});
  }
  return p;
}

static void change(Pairs &p, const std::string &key, const std::string &value) {
  for (auto &x : p)
    if (x.first == key) { x.second = value; return; }
  p.push_back({key, value});
}

static void unset_addresses_are_empty_and_accepted() {
  Config c = base(), n;
  for (size_t i = 0; i < SETTINGS_NFIELDS; i++)
    if (!strcmp(SETTINGS_FIELDS[i].name, "ip")) expect(settingsValue(c, SETTINGS_FIELDS[i]).empty(), "unset ip is empty");
  SettingsResult r = apply(c, n, page(c), true);
  expect(r.error.empty() && !r.reboot && r.apply == 0, "saving the page unchanged is accepted and does nothing");
  expect(!memcmp(&n, &c, sizeof(n)), "record unchanged");
}

static const char *const NEEDS_STATIC = "Addresses need Fixed address on; otherwise the router's values are used.";

static void addresses_on_dhcp_refused() {
  Config c = base(), n;
  Pairs p = page(c);
  change(p, "dns", "198.51.100.7");
  expect(apply(c, n, p, true).error == NEEDS_STATIC, "DNS typed on DHCP refused (form)");
  expect(apply(c, n, {{"dns", "198.51.100.7"}}).error == NEEDS_STATIC, "DNS on DHCP refused (API)");
  for (const char *k : {"ip", "gateway", "netmask"})
    expect(apply(c, n, {{k, "192.0.2.9"}}).error == NEEDS_STATIC, k);
  set(c.ip, 203, 0, 113, 9);
  expect(apply(c, n, {{"ip", "203.0.113.9"}}).error == NEEDS_STATIC, "also the stored value while DHCP stays on");
}

static void stored_values_hidden_on_dhcp() {
  Config c = base();
  set(c.ip, 203, 0, 113, 9);
  for (size_t i = 0; i < SETTINGS_NFIELDS; i++) {
    const SettingsField &f = SETTINGS_FIELDS[i];
    if (f.type != F_IP) continue;
    expect(settingsValue(c, f).empty(), "no address value on DHCP, so the backup can be posted back");
    if (!strcmp(f.name, "ip")) expect(settingsStoredStatic(c, f) == "203.0.113.9", "stored address named");
    if (!strcmp(f.name, "netmask")) expect(settingsStoredStatic(c, f) == "255.255.255.0", "netmask of a stored set");
  }
  set(c.ip, 0, 0, 0, 0);
  for (size_t i = 0; i < SETTINGS_NFIELDS; i++)
    expect(settingsStoredStatic(c, SETTINGS_FIELDS[i]).empty(), "no earlier static setup: nothing to prefill");
}

static void static_off_keeps_stored_values() {
  Config c = base(), n;
  c.static_ip = 1;
  set(c.ip, 203, 0, 113, 9);
  set(c.gateway, 203, 0, 113, 1);
  set(c.dns, 203, 0, 113, 1);
  Pairs p = page(c);  // the boxes hold the stored values
  for (size_t i = 0; i < p.size(); i++)
    if (p[i].first == "static_ip") { p.erase(p.begin() + i); break; }  // box unticked
  SettingsResult r = apply(c, n, p, true);
  expect(r.error.empty() && r.reboot && !n.static_ip && addr(n.ip, "203.0.113.9"), "switched off, set kept");
  change(p, "dns", "198.51.100.7");
  expect(apply(c, n, p, true).error == NEEDS_STATIC, "a new address while switching off is refused");
}

static void static_on_takes_the_lease() {
  Config c = base(), n;
  Pairs p = page(c);
  change(p, "static_ip", "1");
  SettingsResult r = apply(c, n, p, true);
  expect(r.error.empty() && r.reboot, "static on with empty boxes accepted");
  expect(addr(n.ip, "192.0.2.50") && addr(n.gateway, "192.0.2.1") && addr(n.netmask, "255.255.255.0") &&
             addr(n.dns, "192.0.2.53"), "all four from the lease");
  change(p, "dns", "198.51.100.7");
  r = apply(c, n, p, true);
  expect(r.error.empty() && addr(n.dns, "198.51.100.7") && addr(n.ip, "192.0.2.50"), "typed DNS, rest from the lease");
  r = apply(c, n, {{"static_ip", "1"}});
  expect(r.error.empty() && addr(n.ip, "192.0.2.50") && addr(n.dns, "192.0.2.53"), "API: static_ip alone");
  r = apply(c, n, p, true, LiveNet());
  expect(!r.error.empty(), "no lease and nothing entered: refused");
}

static void static_with_stored_values() {
  Config c = base(), n;
  set(c.ip, 203, 0, 113, 9);
  set(c.gateway, 203, 0, 113, 1);
  Pairs empty_boxes = page(c);
  change(empty_boxes, "static_ip", "1");
  SettingsResult r = apply(c, n, empty_boxes, true);
  expect(r.error.empty() && addr(n.ip, "203.0.113.9") && addr(n.gateway, "203.0.113.1") &&
             addr(n.netmask, "255.255.255.0") && addr(n.dns, "192.0.2.53"),
         "form, empty boxes: stored where present, lease otherwise");
  Config m;
  expect(apply(c, m, {{"static_ip", "1"}}).error.empty() && !memcmp(&m, &n, sizeof(n)), "API gives the same record");
  r = apply(c, n, {{"static_ip", "1"}});
  expect(r.error.empty() && addr(n.ip, "203.0.113.9"), "API: stored addresses are used");
  expect(addr(n.dns, "192.0.2.53"), "the DNS never entered comes from the lease");
  r = apply(c, n, {{"static_ip", "1"}}, false, LiveNet());
  expect(r.error.empty() && addr(n.dns, "203.0.113.1"), "without a lease the gateway is the DNS server");
  c.static_ip = 1;
  set(c.dns, 203, 0, 113, 1);
  Pairs p = page(c);
  change(p, "dns", "198.51.100.7");
  r = apply(c, n, p, true);
  expect(r.error.empty() && r.reboot && addr(n.dns, "198.51.100.7"), "DNS change on a static record saves");
  change(p, "dns", "");
  r = apply(c, n, p, true);
  expect(r.error.empty() && addr(n.dns, "203.0.113.1"), "emptied DNS becomes the gateway");
  change(p, "ip", "");
  expect(!apply(c, n, p, true).error.empty(), "emptied address on static refused");
  change(p, "ip", "203.0.113");
  expect(apply(c, n, p, true).error.rfind("bad address", 0) == 0, "three parts are not an address");
}

static void unrelated_save_is_not_blocked() {
  Config c, n;
  configDefaults(c);  // no SSID stored
  strcpy(c.hostname, "Old_Name");
  expect(apply(c, n, {{"led_inverted", "0"}}).error.empty(), "empty SSID and an old hostname do not block");
  expect(!apply(c, n, {{"hostname", "bad name"}}).error.empty(), "new hostname with a blank refused");
  expect(!apply(c, n, {{"hostname", "abcdefghijklmnopqrstuvwxy"}}).error.empty(), "25 characters refused");
  expect(apply(c, n, {{"hostname", "abcdefghijklmnopqrstuvwx"}}).error.empty(), "24 characters accepted");
  c = base();
  expect(!apply(c, n, {{"wifi_ssid", ""}}).error.empty(), "clearing the SSID refused");
}

static void blanks_kept_in_names_and_passwords() {
  Config c = base(), n;
  SettingsResult r = apply(c, n, {{"wifi_ssid", " my net "}, {"wifi_pass", " pass word "}, {"ntp_server", " ntp "}});
  expect(r.error.empty() && !strcmp(n.wifi_ssid, " my net ") && !strcmp(n.wifi_pass, " pass word "), "kept");
  expect(!strcmp(n.ntp_server, "ntp"), "trimmed elsewhere");
}

static void unreadable_values_refused() {
  Config c = base(), n;
  const char *bad[][2] = {{"mqtt_enabled", "enable"}, {"tz_offset_min", ""}, {"tz_offset_min", "1h"}, {"time_zone", ""}, {"time_zone", "EST"},
                          {"mqtt_port", "70000"}, {"poll_ms", "-1"}, {"uart_mode", "soft"}, {"rx_pin", "7"},
                          {"led_pin", ""}, {"protocol", "LG"}, {"haier_variant", "2"}};
  for (auto &b : bad) expect(!apply(c, n, {{b[0], b[1]}}).error.empty(), b[0]);
}

static void unknown_requests_refused() {
  Config c = base(), n;
  expect(!apply(c, n, {}).error.empty(), "empty request");
  expect(!apply(c, n, {{"mqtt_enable", "1"}}).error.empty(), "misspelled key");
  expect(!apply(c, n, {{"web_pass_set", "true"}}).error.empty(), "only flags of the backup");
  expect(apply(c, n, {{"web_pass_set", "true"}, {"ap_always", "1"}}).error.empty(), "flags beside a setting");
}

static void passwords() {
  Config c = base(), n;
  expect(apply(c, n, {{"ap_pass", ""}}).error.empty() && !strcmp(n.ap_pass, c.ap_pass), "empty keeps");
  expect(apply(c, n, {{"ap_pass_clear", "1"}, {"ap_pass", ""}}).error.empty() && !n.ap_pass[0], "clear");
  expect(!apply(c, n, {{"ap_pass_clear", "1"}, {"ap_pass", "abcdefgh"}}).error.empty(), "typed and clear refused");
  expect(!apply(c, n, {{"mqtt_pass", "x"}}).error.empty(), "MQTT password without a user refused");
  expect(apply(c, n, {{"mqtt_pass", "x"}, {"mqtt_user", "u"}}).error.empty(), "with a user");
}

static void led_message_names_the_pin() {
  Config c = base(), n;
  SettingsResult r = apply(c, n, {{"uart_mode", "2"}});
  expect(r.error.find("GPIO2") != std::string::npos && r.error.find("none") != std::string::npos, "remedy named");
  r = apply(c, n, {{"uart_mode", "2"}, {"led_pin", "-1"}});
  expect(r.error.empty() && r.apply == (SET_APPLY_UART | SET_APPLY_PINS) && !r.reboot, "UART and pins");
}

static void swapped_uart_keeps_gpio1_and_gpio3() {
  Config c = base(), n;
  SettingsResult r = apply(c, n, {{"uart_mode", "1"}, {"led_pin", "1"}});
  expect(r.error.find("GPIO1") != std::string::npos, "LED on GPIO1 refused with the swapped UART");
  r = apply(c, n, {{"uart_mode", "1"}, {"button_pin", "3"}});
  expect(r.error.find("GPIO3") != std::string::npos, "button on GPIO3 refused with the swapped UART");
  expect(apply(c, n, {{"uart_mode", "1"}, {"led_pin", "2"}}).error.empty(), "LED on GPIO2 is fine");
}

// A stored record may still name GPIO1 / GPIO3 with the swapped UART: the board code leaves those pins alone.
static void swapped_uart_ignores_stored_pins() {
  expect(settingsBoardPin(UART_HW0_SWAP, 1) == -1 && settingsBoardPin(UART_HW0_SWAP, 3) == -1, "1 and 3 unused");
  expect(settingsBoardPin(UART_HW0_SWAP, 2) == 2 && settingsBoardPin(UART_HW0_SWAP, -1) == -1, "other pins kept");
  expect(settingsBoardPin(UART_HW0_TX2, 1) == 1 && settingsBoardPin(UART_SOFT, 3) == 3, "other wirings keep them");
  Config c = base();
  c.uart_mode = UART_HW0_SWAP;
  c.led_pin = 2;
  c.button_pin = -1;
  expect(settingsIgnoredPins(c).empty(), "nothing ignored");
  c.led_pin = 1;
  c.button_pin = 3;
  const std::string s = settingsIgnoredPins(c);
  expect(s.find("LED GPIO1 ignored") != std::string::npos && s.find("button GPIO3 ignored") != std::string::npos,
         "both named");
}

static void only_the_changed_part_restarts() {
  Config c = base(), n;
  // With no update password ArduinoOTA asks for the web password, which takes a restart.
  SettingsResult r = apply(c, n, {{"web_user", "u"}, {"web_pass", "p"}});
  expect(r.error.empty() && r.reboot, "web login without an update password: a restart");
  Config own = c;
  strcpy(own.ota_pass, "pw-ota");
  r = apply(own, n, {{"web_user", "u"}, {"web_pass", "p"}});
  expect(r.error.empty() && !r.reboot && r.apply == SET_APPLY_BRIDGE, "with one: the bridge drops its client");
  own = n;
  r = apply(own, n, {{"web_pass", "p2"}});
  expect(r.error.empty() && !r.reboot && r.apply == SET_APPLY_BRIDGE, "the password alone too");
  expect(apply(c, n, {{"mqtt_port", "1884"}}).apply == SET_APPLY_MQTT, "MQTT only");
  expect(apply(c, n, {{"bridge_port", "4000"}}).apply == SET_APPLY_BRIDGE, "bridge only");
  expect(apply(c, n, {{"protocol", "AUX"}}).apply == SET_APPLY_UART, "protocol");
  Pairs p = page(c);
  p.push_back({"protocol_was", "0"});
  c.protocol = 1;
  c.proto_detected = 1;  // detection ended while the page was open
  r = apply(c, n, p, true);
  expect(r.error.empty() && n.protocol == 1 && n.proto_detected == 1, "detected protocol kept");
}

static void mqtt_wildcards_refused() {
  Config c = base(), n;
  const char *bad[][2] = {{"mqtt_prefix", "home/+"}, {"mqtt_prefix", "home/#"}, {"mqtt_disc_prefix", "ha+"},
                          {"mqtt_disc_prefix", "#"}};
  for (auto &b : bad) expect(!apply(c, n, {{b[0], b[1]}}).error.empty(), b[1]);
  strcpy(c.mqtt_prefix, "home/#");  // stored by an earlier version: an unrelated save is not blocked
  expect(apply(c, n, {{"hostname", "attic"}}).error.empty(), "stored wildcard kept");
}

static void mqtt_names_follow() {
  Config c = base(), n;
  expect(!strcmp(settingsMqttBase(c), c.hostname), "empty base topic is the hostname");
  strcpy(c.mqtt_prefix, c.hostname);  // as records stored by earlier builds have it
  expect(apply(c, n, {{"hostname", "attic"}}).error.empty() && !strcmp(settingsMqttBase(n), "attic"), "follows");
  strcpy(c.mqtt_prefix, "home/ac");
  expect(apply(c, n, {{"hostname", "attic"}}).error.empty() && !strcmp(settingsMqttBase(n), "home/ac"), "own kept");
  expect(apply(c, n, {{"hostname", "attic"}, {"mqtt_prefix", c.hostname}}).error.empty() &&
             !strcmp(n.mqtt_prefix, c.hostname), "old name typed as base topic in the same save stays");
  c.mqtt_disc_prefix[0] = 0;
  expect(!strcmp(settingsDiscoveryPrefix(c), "homeassistant"), "discovery prefix default");
}

static void self_clean_fields() {
  Config c = base(), n;
  SettingsResult r = apply(c, n, {{"clean_weekday", "tuesday"}, {"clean_hour", "23"}, {"clean_minute", "55"}});
  expect(r.error.empty() && !r.reboot && r.apply == 0, "self clean time restarts nothing");
  expect(n.clean_weekday == 2 && n.clean_hour == 23 && n.clean_minute == 55, "stored");
  expect(apply(c, n, {{"clean_weekday", "6"}}).error.empty() && n.clean_weekday == 6, "day by number");
  expect(apply(c, n, {{"clean_enabled", "off"}}).error.empty() && !n.clean_enabled, "off");
  const char *bad[][2] = {{"clean_weekday", "7"}, {"clean_hour", "24"}, {"clean_minute", "60"}};
  for (auto &b : bad) expect(!apply(c, n, {{b[0], b[1]}}).error.empty(), b[0]);

  // A change of the switch, day or time disarms the schedule; anything else leaves it in force.
  c.clean_armed_since = 1798945200;
  const char *moved[][2] = {{"clean_enabled", "off"}, {"clean_weekday", "1"}, {"clean_hour", "4"},
                            {"clean_minute", "1"}};
  for (auto &m : moved)
    expect(apply(c, n, {{m[0], m[1]}}).error.empty() && n.clean_armed_since == 0, m[0]);
  expect(apply(c, n, {{"clean_hour", "3"}}).error.empty() && n.clean_armed_since == 1798945200, "same hour: kept");
  expect(apply(c, n, {{"hostname", "attic"}}).error.empty() && n.clean_armed_since == 1798945200, "other: kept");
  c.clean_enabled = 0;
  expect(apply(c, n, {{"clean_enabled", "on"}}).error.empty() && n.clean_armed_since == 0, "switched on again");
}

static void time_zone_setting() {
  const std::string refused = "Time zone: pick one from the list or enter a POSIX rule such as EST5EDT,M3.2.0,M11.1.0";
  Config c = base(), n;
  c.clean_armed_since = 1798945200;
  SettingsResult r = apply(c, n, {{"time_zone", " EST5EDT,M3.2.0,M11.1.0 "}});
  expect(r.error.empty() && !strcmp(n.time_zone, "EST5EDT,M3.2.0,M11.1.0"), "a rule is taken, trimmed");
  expect(!r.reboot && r.apply == SET_APPLY_TIME, "applied without a restart");
  expect(n.clean_armed_since == 0, "the schedule is in force anew");

  const Config east = n;
  Config stored = east;
  stored.clean_armed_since = 1798945200;
  r = apply(stored, n, {{"time_zone", "EST5EDT,M3.2.0,M11.1.0"}});
  expect(r.error.empty() && !r.apply && n.clean_armed_since == 1798945200, "the same rule changes nothing");
  r = apply(stored, n, {{"time_zone", "UTC0"}});
  expect(r.error.empty() && !strcmp(n.time_zone, "UTC0") && sizeof(n.time_zone) == 64, "a shorter rule");
  for (size_t i = strlen(n.time_zone); i < sizeof(n.time_zone); i++) expect(!n.time_zone[i], "nothing left over");

  for (const std::string &bad : {std::string("EST5EDT"), std::string(64, 'A'), std::string("UTC0\0x", 6)})
    expect(apply(c, n, {{"time_zone", bad}}).error == refused, "refused with the text");

  // The name of earlier versions.
  r = apply(c, n, {{"tz_offset_min", "-300"}});
  expect(r.error.empty() && !strcmp(n.time_zone, "<-05>5") && !r.reboot && r.apply == SET_APPLY_TIME &&
             n.clean_armed_since == 0,
         "an offset becomes its rule");
  r = apply(c, n, {{"tz_offset_min", "330"}, {"time_zone", "JST-9"}});
  expect(r.error.empty() && !strcmp(n.time_zone, "JST-9"), "ignored beside time_zone");
  expect(apply(c, n, {{"tz_offset_min", "0"}}).error.empty() && !strcmp(n.time_zone, "UTC0"), "offset 0");
  for (const char *v : {"841", "-721"})
    expect(apply(c, n, {{"tz_offset_min", v}}).error == "UTC offset must be -720..840 minutes", v);
  expect(apply(c, n, {{"tz_offset_min", "1h"}}).error == "bad value for tz_offset_min", "not a number");

  for (size_t i = 0; i < SETTINGS_NFIELDS; i++) {
    const SettingsField &f = SETTINGS_FIELDS[i];
    if (strcmp(f.name, "time_zone")) continue;
    const std::string d = settingsDescribeField(i);
    expect(has(d, "\"type\":\"zone\"") && has(d, "\"maxlength\":63") && !f.reboot, "described as a zone");
    expect(has(d, "\"options\":[[\"UTC0\",\"UTC\"],[\"EST5EDT,M3.2.0,M11.1.0\",\"US Eastern (New York, Toronto)\"]"),
           "the zones");
    std::string rule, label;
    size_t k = 0;
    for (; tzChoice(k, rule, label); k++) {
      expect(has(d, "[\"" + rule + "\",\"" + label + "\"]"), label.c_str());
      expect(apply(c, n, {{"time_zone", rule}}).error.empty() && settingsValue(n, f) == rule, label.c_str());
    }
    expect(k == 23, "every zone");
  }
  expect(has(settingsConfigDocument(east), "\"time_zone\":\"EST5EDT,M3.2.0,M11.1.0\""), "in the document");
}

static void raw_request() {
  uint8_t type = 0, len = 0, body[RAW_BODY_MAX];
  expect(!settingsParseRaw("06", "21 01", type, body, len) && type == 6 && len == 2 && body[0] == 0x21, "parsed");
  std::string full;
  for (int i = 0; i < RAW_BODY_MAX; i++) full += "00,";
  expect(!settingsParseRaw("06", full.c_str(), type, body, len) && len == RAW_BODY_MAX, "25 bytes");
  expect(settingsParseRaw("06", (full + "01").c_str(), type, body, len) != nullptr, "26 bytes refused");
  expect(settingsParseRaw("", "01", type, body, len) != nullptr, "type required");
  expect(settingsParseRaw("106", "01", type, body, len) != nullptr, "type above one byte");
  expect(settingsParseRaw("06", "1z", type, body, len) != nullptr, "bad body");
}

// ---------------------------------------------------------------- the description of GET /api/v1/settings
// The fields of the settings form of 2.0.0 before the pages became files: every one of them stays settable.
static const char *const FORM_FIELDS[] = {
    "wifi_ssid", "wifi_pass", "hostname", "static_ip", "ip", "gateway", "netmask", "dns", "ap_ssid", "ap_pass",
    "ap_always", "ntp_server", "time_zone", "web_user", "web_pass", "ota_pass", "uart_mode", "rx_pin", "tx_pin",
    "invert", "protocol", "haier_variant", "aux_enabled", "ping_reply", "poll_ms", "reply_timeout_ms",
    "packet_timeout_ms", "display_inverted", "hlouver_off_value",
    "aux_auto_own",  // newer than that form
    "bridge_enabled", "bridge_port",
    "bridge_pause_engine", "mqtt_enabled", "mqtt_host", "mqtt_port", "mqtt_user", "mqtt_pass", "mqtt_prefix",
    "mqtt_discovery", "mqtt_disc_prefix", "clean_enabled", "clean_weekday", "clean_hour", "clean_minute", "led_pin",
    "led_inverted", "button_pin"};

static void every_form_field_is_described() {
  const size_t n = sizeof(FORM_FIELDS) / sizeof(FORM_FIELDS[0]);
  expect(SETTINGS_NFIELDS == n, "as many fields as the form had");
  for (const char *name : FORM_FIELDS) {
    size_t found = 0;
    for (size_t i = 0; i < SETTINGS_NFIELDS; i++)
      if (has(settingsDescribeField(i), std::string("{\"name\":\"") + name + "\",")) found++;
    expect(found == 1, name);
  }
  for (size_t i = 0; i < SETTINGS_NFIELDS; i++) {
    const std::string d = settingsDescribeField(i);
    expect(!has(d, "\"label\":\"\""), SETTINGS_FIELDS[i].name);
    // The page shows one section per group, and the fields follow each other group by group.
    expect(!i || SETTINGS_FIELDS[i].group >= SETTINGS_FIELDS[i - 1].group, "fields in the order of the groups");
  }
}

// Each described range is the one a save accepts: both ends pass, one beyond either end is refused.
static void described_ranges_are_the_accepted_ones() {
  Config c = base(), n;
  for (size_t i = 0; i < SETTINGS_NFIELDS; i++) {
    const SettingsField &f = SETTINGS_FIELDS[i];
    if (!has(settingsDescribeField(i), "\"type\":\"number\"")) continue;
    expect(has(settingsDescribeField(i), "\"min\":" + std::to_string(f.min) + ",\"max\":" + std::to_string(f.max)),
           f.name);
    expect(f.min < f.max, f.name);
    expect(apply(c, n, {{f.name, std::to_string(f.min)}}).error.empty(), f.name);
    expect(apply(c, n, {{f.name, std::to_string(f.max)}}).error.empty(), f.name);
    expect(!apply(c, n, {{f.name, std::to_string(static_cast<long long>(f.min) - 1)}}).error.empty(), f.name);
    expect(!apply(c, n, {{f.name, std::to_string(static_cast<long long>(f.max) + 1)}}).error.empty(), f.name);
  }
}

// Whether the value itself was refused (not a rule across several fields, such as a pin already in use).
static bool refusedAsValue(const std::string &e) {
  static const char *const REASONS[] = {"bad value", "pin not allowed", "bad UART wiring", "louver off value",
                                        "self clean day", "unknown protocol", "unknown Haier"};
  for (const char *r : REASONS)
    if (e.rfind(r, 0) == 0) return true;
  return false;
}

// Each described option list holds exactly the values a save takes.
static void described_options_are_the_accepted_ones() {
  Config c = base(), n;
  for (size_t i = 0; i < SETTINGS_NFIELDS; i++) {
    const SettingsField &f = SETTINGS_FIELDS[i];
    if (!has(settingsDescribeField(i), "\"type\":\"choice\"")) continue;
    std::vector<int> offered;
    int value;
    std::string label;
    for (size_t k = 0; settingsOption(f, k, value, label); k++) {
      offered.push_back(value);
      expect(!label.empty() && has(settingsDescribeField(i), "[\"" + std::to_string(value) + "\","), f.name);
    }
    expect(!offered.empty(), f.name);
    for (int v = -2; v <= 300; v++) {
      bool listed = false;
      for (int o : offered) listed = listed || o == v;
      const std::string e = apply(c, n, {{f.name, std::to_string(v)}}).error;
      expect(refusedAsValue(e) != listed, f.name);
    }
  }
}

static void description_document() {
  Config c = base();
  set(c.ip, 192, 0, 2, 9);
  set(c.gateway, 192, 0, 2, 1);
  c.uart_mode = UART_HW0_SWAP;
  c.led_pin = 1;
  const std::string groups = settingsDescribeGroups();
  expect(has(groups, "[[\"wifi\",\"Wi-Fi\"],[\"net\",\"Network\"]") && has(groups, "[\"pins\",\"Board pins\"]]"),
         "groups");
  const std::string tail = settingsDescribeTail(c, lease(), "", true);
  expect(has(tail, "\"live\":{\"ip\":\"192.0.2.50\""), "live addresses");
  expect(has(tail, "\"stored\":{\"ip\":\"192.0.2.9\",\"gateway\":\"192.0.2.1\""), "stored addresses");
  expect(has(tail, "\"pins_ignored\":[\"status LED GPIO1 ignored"), "ignored pin");
  expect(has(tail, "\"safe_defaults\":true}"), "safe defaults");
  expect(settingsDescribeTail(base(), LiveNet(), "", false).find("\"pins_ignored\":[],\"safe_defaults\":false}") !=
             std::string::npos,
         "nothing ignored");
}

// The settings page sends the changed fields only: everything else, passwords included, stays as stored.
static void a_partial_save_leaves_the_rest() {
  Config c = base(), n;
  strcpy(c.wifi_pass, "secret-one");
  strcpy(c.web_user, "u");
  strcpy(c.web_pass, "secret-two");
  c.mqtt_enabled = 1;
  strcpy(c.mqtt_host, "broker");
  c.ping_reply = 1;
  const SettingsResult r = apply(c, n, {{"poll_ms", "4000"}});
  expect(r.error.empty() && !r.reboot, "one field saved");
  Config want = c;
  want.poll_ms = 4000;
  expect(!memcmp(&n, &want, sizeof(n)), "nothing else changed");
}

// The whole document as web.cpp sends it, for check_web.py to parse.
static void write_description(const char *path) {
  const Config c = base();
  std::string j = "{\"groups\":" + settingsDescribeGroups() + ",\"fields\":[";
  for (size_t i = 0; i < SETTINGS_NFIELDS; i++) j += (i ? "," : "") + settingsDescribeField(i);
  j += settingsDescribeTail(c, lease(), "192.0.2.54", false);
  FILE *f = fopen(path, "w");
  expect(f && fwrite(j.data(), 1, j.size(), f) == j.size() && !fclose(f), "description written");
}

// The host name follows a protocol chosen by hand (autoname.h).
static std::map<std::string, std::string> discovery(const Config &c) {
  DiscoveryInfo d;
  d.id = d.base = settingsMqttBase(c);
  d.name = c.hostname;
  d.firmware = "1";
  d.discPrefix = settingsDiscoveryPrefix(c);
  d.protocol = "Midea";
  d.caps = CAP_SELF_CLEAN;
  d.targetMin = 16;
  d.targetMax = 30;
  d.auxSensors = false;
  d.extras = apiExtras("{\"eco\":false}");
  std::map<std::string, std::string> out;
  apiDiscovery(d, [](void *ctx, const std::string &t, const std::string &p) {
    (*static_cast<std::map<std::string, std::string> *>(ctx))[t] = p;
  }, &out);
  return out;
}
// The unique id of a payload, "" without one.
static std::string uniqueId(const std::string &payload) {
  const size_t at = payload.find("\"uniq_id\":\"");
  return at == std::string::npos ? std::string() : payload.substr(at, payload.find('"', at + 11) - at);
}

static void auto_name() {
  Config c = base(), n;
  const std::string first = defaultDeviceName().c_str();
  expect(first == c.hostname && std::string(defaultApSsid().c_str()) == first, "default name and hotspot");
  SettingsResult r = apply(c, n, {{"protocol", "midea"}});
  expect(r.error.empty() && !strcmp(n.hostname, "midea-123456") && first == n.mqtt_prefix && !r.reboot,
         "a protocol chosen by hand renames, without a restart");
  expect(settingsMqttBase(n) == first, "base topic unchanged");
  const auto before = discovery(c), after = discovery(n);
  bool same = before.size() == after.size();
  for (const auto &m : before)
    same = same && after.count(m.first) && uniqueId(after.at(m.first)) == uniqueId(m.second);
  expect(same, "discovery topics and unique ids identical");
  expect(std::string(defaultApSsid().c_str()) == first, "the hotspot keeps its name");

  Config typed;
  r = apply(c, typed, {{"protocol", "tcl"}, {"hostname", "den"}});
  expect(r.error.empty() && !strcmp(typed.hostname, "den") && !typed.mqtt_prefix[0], "a typed name is kept");

  Config other;
  r = apply(n, other, {{"protocol", "haier"}});
  expect(!strcmp(other.hostname, "haier-123456") && first == other.mqtt_prefix, "another protocol renames again");
  Config auto_;
  r = apply(other, auto_, {{"protocol", "0"}});
  expect(!strcmp(auto_.hostname, "haier-123456"), "back to auto detect keeps the name until a match");

  // Every automatic name passes the check of a typed one.
  for (int id = PROTO_AUX; id <= PROTO_TCL; id++) {
    Config out;
    r = apply(c, out, {{"hostname", defaultDeviceNameFor(static_cast<ProtoId>(id)).c_str()}});
    expect(r.error.empty(), "automatic name is a valid host name");
  }
  // A compiled or typed name is the user's.
  Config own = base();
  strcpy(own.hostname, "my-ac-unit");
  own.protocol = PROTO_AUX;
  own.proto_detected = 1;
  expect(!autoNameApply(own) && !strcmp(own.hostname, "my-ac-unit") && !own.mqtt_prefix[0], "own name kept");
  Config foreign = own;
  strcpy(foreign.hostname, "midea-ABCDEF");  // another chip's
  expect(!autoNameApply(foreign), "another chip's name kept");
  // A restored backup with the first name and an empty base topic follows the rule at the next start.
  Config restored = base();
  restored.protocol = PROTO_TCL;
  restored.proto_detected = 1;
  expect(autoNameApply(restored) && !strcmp(restored.hostname, "tcl-123456") && first == restored.mqtt_prefix,
         "restored record renamed at boot");
  Config undetected = base();
  expect(!autoNameApply(undetected), "no protocol, no rename");
}

// "Unit holds its own temperature in AUTO", which the builds with telemetry have.
static void aux_auto_setting() {
  const Config c = base();
  Config n;
  const SettingsField *field = nullptr;
  size_t at = 0;
  for (size_t i = 0; i < SETTINGS_NFIELDS; i++)
    if (!strcmp(SETTINGS_FIELDS[i].name, "aux_auto_own")) { field = &SETTINGS_FIELDS[i]; at = i; }
  expect(field != nullptr, "auto: the field");
  if (!field) return;
  expect(has(settingsDescribeField(at), "\"group\":\"aux\"") && has(settingsDescribeField(at), "\"type\":\"bool\"") &&
             has(settingsDescribeField(at), "\"label\":\"Unit holds its own temperature in AUTO\""),
         "auto: described as a switch of the AUX section");
  expect(auxAutoOwn(c) && has(settingsConfigDocument(c), "\"aux_auto_own\":1"), "auto: on by default");
  for (const char *off : {"0", "off", "false", "no"}) {
    const SettingsResult r = apply(c, n, {{"aux_auto_own", off}});
    expect(r.error.empty() && !r.reboot && r.apply == 0 && !auxAutoOwn(n) &&
               !memcmp(n.aux_auto_mark, AUX_AUTO_SEND, 3),
           off);
  }
  Config want = c;
  memcpy(want.aux_auto_mark, AUX_AUTO_SEND, 3);
  expect(!memcmp(&n, &want, sizeof(n)) && has(settingsConfigDocument(n), "\"aux_auto_own\":0"),
         "auto: off changes nothing else and is shown");
  const Config off = n;
  for (const char *on : {"1", "on", "true", "yes"}) {
    const SettingsResult r = apply(off, n, {{"aux_auto_own", on}});
    expect(r.error.empty() && !r.reboot && r.apply == 0 && !memcmp(&n, &c, sizeof(n)), on);
  }
  expect(!apply(c, n, {{"aux_auto_own", "2"}}).error.empty() && !apply(c, n, {{"aux_auto_own", ""}}).error.empty(),
         "auto: another word is refused");
  // A request that lacks the key leaves the stored value, the form's too: an older form cannot know the field.
  for (const Config &before : {c, off})
    for (bool form : {false, true}) {
      const SettingsResult r = apply(before, n, {{"poll_ms", "4000"}}, form);
      expect(r.error.empty() && auxAutoOwn(n) == auxAutoOwn(before), "auto: unsent stays");
    }
}

// The web server takes a body of at most MSB_MAX_BODY bytes (lib/MsbWebServer): the longest
// configuration, as the document that is restored and as the page's form, has to fit it.
static void longest_settings_fit_a_request_body() {
  const size_t MAX_BODY = 4096;  // MSB_MAX_BODY
  Config c = base();
  for (size_t i = 0; i < SETTINGS_NFIELDS; i++) {
    const SettingsField &f = SETTINGS_FIELDS[i];
    if (f.type != F_STR && f.type != F_PASS && f.type != F_TZ) continue;
    char *text = reinterpret_cast<char *>(&c) + f.off;
    memset(text, '"', f.size - 1);  // two bytes in JSON, three in a URL-encoded form
    text[f.size - 1] = 0;
  }
  expect(settingsConfigDocument(c).size() <= MAX_BODY, "the longest configuration document fits a request body");
  auto encoded = [](const std::string &s) {
    size_t n = 0;
    for (const char ch : s) n += isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == ' ' ? 1 : 3;
    return n;
  };
  size_t body = 0;
  Pairs p = page(c);
  p.push_back({"protocol_was", "4"});
  for (size_t i = 0; i < SETTINGS_NFIELDS; i++) {
    const SettingsField &f = SETTINGS_FIELDS[i];
    if (f.type == F_PASS) p.push_back({std::string(f.name) + "_clear", "1"});
    // A password is never shown, so page() has none; a typed one is as long as the field.
    if (f.type == F_PASS) change(p, f.name, std::string(f.size - 1, '"'));
  }
  for (const auto &x : p) body += encoded(x.first) + 1 + encoded(x.second) + 1;
  expect(body <= MAX_BODY, "the longest form fits a request body");
}

// The largest JSON post the settings rules accept: every field, every password's clear box (the password box empty) and
// "..._set" flag, and the form's own keys. It has to pass the field limit of the request parser.
static void the_largest_post_is_taken() {
  const Config c = base();
  Pairs p = page(c);
  for (size_t i = 0; i < SETTINGS_NFIELDS; i++) {
    const SettingsField &f = SETTINGS_FIELDS[i];
    if (f.type == F_BOOL && settingsValue(c, f) != "1") p.push_back({f.name, "0"});
    if (f.type == F_PASS) {
      p.push_back({std::string(f.name) + "_clear", ""});
      p.push_back({std::string(f.name) + "_set", "1"});
    }
  }
  p.push_back({"protocol_was", "0"});
  p.push_back({"tz_offset_min", "0"});
  std::string json = "{";
  for (const auto &x : p) {
    json += std::string(json.size() > 1 ? "," : "") + "\"" + x.first + "\":\"";
    for (const char ch : x.second) json += ch == '"' || ch == '\\' ? std::string("\\") + ch : std::string(1, ch);
    json += "\"";
  }
  json += "}";
  std::vector<JsonField> in;
  std::string err;
  expect(p.size() <= API_MAX_FIELDS, "the largest post is within the field limit");
  expect(apiParseObject(json.c_str(), in, err) && in.size() == p.size(), "and is parsed");
  Config n = c;
  const SettingsResult r = settingsApply(c, n, in, true, lease());
  expect(r.error.empty(), "and applied");
}

int main(int argc, char **argv) {
  the_largest_post_is_taken();
  longest_settings_fit_a_request_body();
  auto_name();
  if (argc > 1) write_description(argv[1]);
  if (argc > 2) {
    const std::string j = settingsConfigDocument(base());
    FILE *f = fopen(argv[2], "w");
    expect(f && fwrite(j.data(), 1, j.size(), f) == j.size() && !fclose(f), "config document written");
  }
  time_zone_setting();
  every_form_field_is_described();
  described_ranges_are_the_accepted_ones();
  described_options_are_the_accepted_ones();
  description_document();
  a_partial_save_leaves_the_rest();
  expect(pinAllowed(5) && !pinAllowed(6) && !pinAllowed(17), "pin rules");
  unset_addresses_are_empty_and_accepted();
  addresses_on_dhcp_refused();
  stored_values_hidden_on_dhcp();
  static_off_keeps_stored_values();
  static_on_takes_the_lease();
  static_with_stored_values();
  unrelated_save_is_not_blocked();
  blanks_kept_in_names_and_passwords();
  unreadable_values_refused();
  unknown_requests_refused();
  passwords();
  led_message_names_the_pin();
  swapped_uart_keeps_gpio1_and_gpio3();
  swapped_uart_ignores_stored_pins();
  only_the_changed_part_restarts();
  mqtt_names_follow();
  mqtt_wildcards_refused();
  self_clean_fields();
  aux_auto_setting();
  raw_request();
  printf("%d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
