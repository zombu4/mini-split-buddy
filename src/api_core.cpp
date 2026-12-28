// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// api_core.cpp - see api_core.h.
// Home Assistant discovery keys, abbreviations and the empty retained payload that removes an entity:
// https://www.home-assistant.io/integrations/mqtt/ ; climate keys, the allowed modes and "None" as the payload that
// resets a state: https://www.home-assistant.io/integrations/climate.mqtt/
#include "api_core.h"
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

const char *boolText(bool b) { return b ? "true" : "false"; }

std::string jsonText(const std::string &s) { return "\"" + apiEscape(s) + "\""; }

// A text in flash (or in RAM) as a string. S("...") keeps a literal in flash: on the ESP8266 a plain literal takes
// RAM for as long as the firmware runs.
std::string flash(PGM_P p) {
  std::string s(strlen_P(p), '\0');
  memcpy_P(&s[0], p, s.size());
  return s;
}
#define S(literal) flash(PSTR(literal))

// One decimal, or null for a value the unit does not report.
std::string number(float v) {
  if (std::isnan(v)) return "null";
  char b[16];
  snprintf(b, sizeof(b), "%.1f", static_cast<double>(v));
  return b;
}

std::string lower(const std::string &s) {
  std::string o = s;
  for (char &c : o)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return o;
}

void skipSpace(const char *&p) {
  while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
}

// p is on the opening quote; on success it is behind the closing one.
bool parseString(const char *&p, std::string &out, std::string &err) {
  out.clear();
  for (p++; *p && *p != '"'; p++) {
    if (static_cast<unsigned char>(*p) < 0x20) { err = "control character in a string"; return false; }
    if (*p != '\\') { out += *p; continue; }
    p++;
    switch (*p) {
      case '"': case '\\': case '/': out += *p; break;
      case 'b': out += '\b'; break;
      case 'f': out += '\f'; break;
      case 'n': out += '\n'; break;
      case 'r': out += '\r'; break;
      case 't': out += '\t'; break;
      case 'u': {
        char hex[5] = {0};
        for (int i = 0; i < 4; i++) {
          if (!p[1] || !strchr("0123456789abcdefABCDEF", p[1])) { err = "bad \\u escape"; return false; }
          hex[i] = *++p;
        }
        long v = strtol(hex, nullptr, 16);
        if (v == 0 || v > 0x7F) { err = "non-ASCII \\u escape"; return false; }
        out += static_cast<char>(v);
        break;
      }
      default: err = "bad escape"; return false;
    }
  }
  if (*p != '"') { err = "unterminated string"; return false; }
  p++;
  return true;
}

// A JSON number: -?digits(.digits)?([eE][+-]?digits)?
bool isNumber(const std::string &s) {
  const char *p = s.c_str();
  auto digits = [&p]() {
    const char *start = p;
    while (*p >= '0' && *p <= '9') p++;
    return p != start;
  };
  if (*p == '-') p++;
  if (!digits()) return false;
  if (*p == '.') { p++; if (!digits()) return false; }
  if (*p == 'e' || *p == 'E') {
    p++;
    if (*p == '+' || *p == '-') p++;
    if (!digits()) return false;
  }
  return *p == 0;
}

// "1/on/true/yes" -> 1, "0/off/false/no" -> 0, anything else -> -1.
int switchValue(const std::string &v) {
  std::string s = lower(v);
  if (s == "1" || s == "on" || s == "true" || s == "yes") return 1;
  if (s == "0" || s == "off" || s == "false" || s == "no") return 0;
  return -1;
}

int fanValue(const std::string &name) {
  std::string s = lower(name);
  if (s == "mute") return CF_QUIET;  // the name used by firmware 1.0.2
  for (int f = CF_AUTO; f <= CF_QUIET; f++)
    if (s == apiFanName(static_cast<ClFan>(f))) return f;
  return -1;
}

int swingValue(const std::string &name) {
  std::string s = lower(name);
  for (int v = CS_OFF; v <= CS_BOTH; v++)
    if (s == apiSwingName(static_cast<ClSwing>(v))) return v;
  return -1;
}

std::vector<ClMode> modesOf(uint32_t caps) {
  std::vector<ClMode> m = {CL_OFF, CL_AUTO, CL_COOL};
  if (caps & CAP_DRY) m.push_back(CL_DRY);
  if (caps & CAP_HEAT) m.push_back(CL_HEAT);
  if (caps & CAP_FAN_ONLY) m.push_back(CL_FAN);
  return m;
}
std::vector<ClFan> fansOf(uint32_t caps) {
  std::vector<ClFan> f = {CF_AUTO, CF_LOW, CF_MEDIUM, CF_HIGH};
  if (caps & CAP_TURBO) f.push_back(CF_TURBO);
  if (caps & CAP_QUIET) f.push_back(CF_QUIET);
  return f;
}
std::vector<ClSwing> swingsOf(uint32_t caps) {
  std::vector<ClSwing> s = {CS_OFF};
  if (caps & CAP_SWING_V) s.push_back(CS_VERTICAL);
  if (caps & CAP_SWING_H) s.push_back(CS_HORIZONTAL);
  if ((caps & CAP_SWING_V) && (caps & CAP_SWING_H)) s.push_back(CS_BOTH);
  return s;
}

std::string modeList(uint32_t caps) {
  std::string o;
  for (ClMode m : modesOf(caps)) o += (o.empty() ? "[" : ",") + jsonText(apiModeName(m));
  return o + "]";
}
std::string fanList(uint32_t caps) {
  std::string o;
  for (ClFan f : fansOf(caps)) o += (o.empty() ? "[" : ",") + jsonText(apiFanName(f));
  return o + "]";
}
std::string swingList(uint32_t caps) {
  std::string o;
  for (ClSwing s : swingsOf(caps)) o += (o.empty() ? "[" : ",") + jsonText(apiSwingName(s));
  return o + "]";
}

const JsonField *find(const std::vector<JsonField> &v, const std::string &key) {
  for (const JsonField &f : v)
    if (f.key == key) return &f;
  return nullptr;
}

// A nullptr-terminated list of names as a JSON array.
std::string nameList(const char *const *names) {
  std::string o = "[";
  for (size_t i = 0; names && names[i]; i++) o += (i ? "," : "") + jsonText(flash(names[i]));
  return o + "]";
}

// The members a capabilities entry has for an extra its module describes.
std::string describe(const ExtraInfo &x) {
  std::string j = S(",\"kind\":\"");
  j += x.kind == EX_BOOL ? S("bool") : x.kind == EX_NUMBER ? S("number") : S("choice");
  j += S("\",\"available\":") + boolText(x.available);
  if (x.kind == EX_NUMBER) {
    j += S(",\"min\":") + std::to_string(x.min) + S(",\"max\":") + std::to_string(x.max) +
         S(",\"step\":") + std::to_string(x.step);
  } else if (x.kind == EX_CHOICE) {
    j += S(",\"options\":") + nameList(x.options);
    if (x.labels) j += S(",\"labels\":") + nameList(x.labels);
  }
  if (*x.unit) j += S(",\"unit\":") + jsonText(flash(x.unit));
  if (x.help) j += S(",\"help\":") + jsonText(flash(x.help));
  return j;
}

// A Jinja dictionary that maps each of from to the entry of to at the same place. The names are the firmware's own
// option and label texts, which hold no quote or backslash.
std::string jinjaMap(const char *const *from, const char *const *to) {
  std::string o = "{";
  for (size_t i = 0; from[i] && to[i]; i++)
    o += std::string(i ? "," : "") + "'" + flash(from[i]) + "':'" + flash(to[i]) + "'";
  return o + "}";
}

// ---------------------------------------------------------------- discovery
// Every extras key the modules report, with the entity name. An entity of one of these that the active module does
// not have is removed, so nothing stays behind after a protocol change.
struct Known {
  const char *key, *name;
};
// The table is in flash, so its texts are arrays inside it and an entry is copied out before it is used.
struct KnownText {
  char key[24], name[28];
};
const KnownText KNOWN_EXTRAS[] PROGMEM = {
    {"power", "Power"},           {"turbo", "Turbo"},          {"mute", "Mute"},        {"quiet", "Quiet"},
    {"sleep", "Sleep"},           {"health", "Health"},        {"clean", "Self clean"}, {"display", "Display"},
    {"mildew", "Anti-fungus"},    {"power_limit", "Power limit"},                      {"eco", "Eco"},
    {"comfort", "Comfort"},       {"heat_10c", "10 \xC2\xB0" "C heat"},   {"self_clean", "Self clean running"},
    {"sterilize_clean", "Sterilize clean running"},            {"power_limit_value", "Power limit value"},
    {"vertical_louver", "Vertical louver"},                    {"last_error", "Last command error"},
    {"fahrenheit", "Fahrenheit display"},                      {"beeper", "Beeper"},
    {"freeze_protection", "Freeze protection"},                {"lock_remote", "Remote control lock"},
    {"horizontal_louver", "Horizontal louver"},                {"fan_step", "Fan step"},
    {"vertical_swing_range", "Vertical swing range"},          {"horizontal_swing_range", "Horizontal swing range"},
};

// Entities published under abbreviated keys by earlier builds of this firmware. Their retained config messages stay
// on the broker until an empty one replaces them.
struct Retired {
  const char *component, *key;
};
const Retired RETIRED_ENTITIES[] = {{"switch", "powlim"}, {"sensor", "vlouver"}, {"binary_sensor", "steri_clean"}};

// The name of an extras key, "" for a key without a table entry.
std::string extraName(const std::string &key) {
  for (const KnownText &k : KNOWN_EXTRAS)
    if (!strcmp_P(key.c_str(), k.key)) return flash(k.name);
  return std::string();
}

bool knownExtra(const std::string &key) { return !extraName(key).empty(); }

struct Builder {
  const DiscoveryInfo &d;
  DiscoveryEmit emit;
  void *ctx;
  size_t first, count;  // the window of message numbers that go to emit
  mutable size_t n;     // number of the next message

  void out(const std::string &t, const std::string &payload) const {
    if (n >= first && n - first < count) emit(ctx, t, payload);
    n++;
  }

  std::string topic(const char *component, const std::string &object) const {
    return d.discPrefix + "/" + component + "/" + object + "/config";
  }
  // The members every entity has: unique id, availability, device.
  std::string common(const std::string &uid) const {
    return ",\"uniq_id\":" + jsonText(uid) + ",\"avty_t\":" + jsonText(d.base + "/availability") +
           ",\"dev\":{\"ids\":[" + jsonText(d.id) + "],\"name\":" + jsonText(d.name) +
           ",\"mf\":\"Mini Split Buddy\",\"mdl\":" + jsonText(std::string(d.protocol) + " protocol") +
           ",\"sw\":" + jsonText(d.firmware) + "}";
  }
  std::string state() const { return jsonText(d.base + "/state"); }

  void climate() const {
    const std::string st = state();
    const std::string set = d.base + "/set/";
    std::string p = "{\"name\":null" + common(d.id + "_climate") + ",\"modes\":" + modeList(d.caps) +
                    ",\"fan_modes\":" + fanList(d.caps);
    p += ",\"min_temp\":" + number(d.targetMin) + ",\"max_temp\":" + number(d.targetMax) +
         ",\"temp_step\":" + ((d.caps & CAP_HALF_DEG) ? "0.5" : "1") + ",\"precision\":0.1";
    p += ",\"mode_cmd_t\":" + jsonText(set + "mode") + ",\"mode_stat_t\":" + st +
         ",\"mode_stat_tpl\":\"{{ value_json.climate.mode }}\"";
    p += ",\"temp_cmd_t\":" + jsonText(set + "temperature") + ",\"temp_stat_t\":" + st +
         ",\"temp_stat_tpl\":\"{{ value_json.climate.target }}\"";
    p += ",\"fan_mode_cmd_t\":" + jsonText(set + "fan") + ",\"fan_mode_stat_t\":" + st +
         ",\"fan_mode_stat_tpl\":\"{{ value_json.climate.fan }}\"";
    if (d.caps & (CAP_SWING_V | CAP_SWING_H))
      p += ",\"swing_modes\":" + swingList(d.caps) + ",\"swing_mode_cmd_t\":" + jsonText(set + "swing") +
           ",\"swing_mode_stat_t\":" + st + ",\"swing_mode_stat_tpl\":\"{{ value_json.climate.swing }}\"";
    p += ",\"curr_temp_t\":" + st + ",\"curr_temp_tpl\":\"{{ value_json.climate.room }}\"}";
    out(topic("climate", d.id), p);
  }

  // value is a path below value_json; temperature sensors are measurements in degrees C.
  void sensor(const char *key, const std::string &name, const std::string &value, const char *unit,
              bool temperature, bool present) const {
    const std::string object = d.id + "_" + key;
    if (!present) { out(topic("sensor", object), ""); return; }
    std::string p = "{\"name\":" + jsonText(name) + common(object) + ",\"stat_t\":" + state() +
                    ",\"val_tpl\":\"{{ value_json." + value + " }}\"";
    if (unit) p += ",\"unit_of_meas\":" + jsonText(unit);
    if (temperature) p += ",\"dev_cla\":\"temperature\",\"stat_cla\":\"measurement\"";
    out(topic("sensor", object), p + "}");
  }

  // Turns the weekly self clean on and off; removed for a module that cannot start one.
  void cleanSwitch() const {
    const std::string object = d.id + "_clean_schedule";
    if (!(d.caps & CAP_SELF_CLEAN)) { out(topic("switch", object), ""); return; }
    out(topic("switch", object),
        "{\"name\":\"Weekly self clean\"" + common(object) + ",\"stat_t\":" + state() +
            ",\"val_tpl\":\"{{ 'ON' if value_json.self_clean_schedule.enabled else 'OFF' }}\"" +
            ",\"cmd_t\":" + jsonText(d.base + "/set/clean_schedule") + ",\"pl_on\":\"ON\",\"pl_off\":\"OFF\"}");
  }

  // A writable extra that takes a number: a number box. A reading outside the range (a unit that reports 0 for a
  // limit that was never set) resets the entity to unknown: "None"
  // (https://www.home-assistant.io/integrations/number.mqtt/, payload_reset).
  std::string numberEntity(const Known &k, const ExtraInfo &x) const {
    const std::string v = S("value_json.climate.extras.") + k.key;
    std::string p = S("{\"name\":") + jsonText(k.name) + common(d.id + "_" + k.key) + S(",\"stat_t\":") + state() +
                    S(",\"val_tpl\":\"{{ ") + v + S(" if ") + std::to_string(x.min) + S(" <= (") + v + S(" | default(0)) <= ") +
                    std::to_string(x.max) +
                    S(" else 'None' }}\",\"cmd_t\":") + jsonText(d.base + "/set/" + k.key) +
                    S(",\"cmd_tpl\":\"{{ value | int }}\",\"min\":") + std::to_string(x.min) +
                    S(",\"max\":") + std::to_string(x.max) + S(",\"step\":") + std::to_string(x.step) +
                    S(",\"mode\":\"box\"");
    if (*x.unit) p += S(",\"unit_of_meas\":") + jsonText(flash(x.unit));
    return p + "}";
  }

  // A writable extra with a list of values: a select. With labels, the entity shows them and the templates translate
  // to and from the values the module takes (https://www.home-assistant.io/integrations/select.mqtt/).
  std::string selectEntity(const Known &k, const ExtraInfo &x) const {
    const std::string v = S("value_json.climate.extras.") + k.key;
    std::string p = S("{\"name\":") + jsonText(k.name) + common(d.id + "_" + k.key) + S(",\"stat_t\":") + state() +
                    S(",\"cmd_t\":") + jsonText(d.base + "/set/" + k.key);
    if (x.labels) {
      p += S(",\"val_tpl\":") +
           jsonText("{{ " + jinjaMap(x.options, x.labels) + S(".get(") + v + S(" | string, 'None') }}"));
      p += S(",\"cmd_tpl\":") + jsonText("{{ " + jinjaMap(x.labels, x.options) + S("[value] }}"));
    } else {
      p += S(",\"val_tpl\":") + jsonText("{{ " + v + " }}");
    }
    return p + S(",\"ops\":") + nameList(x.labels ? x.labels : x.options) + "}";
  }

  // One extras key. A writable one is a switch (boolean), number or select (as its module describes it); a read-only
  // boolean is a binary sensor, anything else a sensor. The other components of the key are removed, and all of them
  // for a setting this unit does not have.
  void extra(const Known &k) const {
    const std::string object = d.id + "_" + k.key;
    const JsonField *f = find(d.extras, k.key);  // nullptr: the key has no entity with a value
    // last_error is in the extras only while there is an error; its sensor is there for the modules that have it.
    const bool lastError = !strcmp(k.key, "last_error") &&
                           (!strcmp(d.protocol, "Midea") || !strcmp(d.protocol, "TCL") || !strcmp(d.protocol, "Haier"));
    bool readOnly = false;
    for (const std::string &r : d.readOnly)
      if (r == k.key) readOnly = true;
    const ExtraInfo *x = nullptr;
    for (const auto &i : d.info)
      if (i.first == k.key) x = &i.second;
    if (x && !x->available) f = nullptr;
    const bool isNumber = f && !readOnly && x && x->kind == EX_NUMBER;
    const bool isSelect = f && !readOnly && x && x->kind == EX_CHOICE;
    const bool isSwitch = f && f->type == J_BOOL && !readOnly;
    const bool isBinary = f && f->type == J_BOOL && readOnly;
    const bool isSensor = (f && f->type != J_BOOL && !isNumber && !isSelect) || lastError;
    const std::string value = std::string("{{ value_json.climate.extras.") + k.key;

    if (isSwitch) {
      out(topic("switch", object),
          "{\"name\":" + jsonText(k.name) + common(object) + ",\"stat_t\":" + state() +
              ",\"val_tpl\":\"{{ 'ON' if value_json.climate.extras." + k.key + " else 'OFF' }}\"" +
              ",\"cmd_t\":" + jsonText(d.base + "/set/" + k.key) + ",\"pl_on\":\"ON\",\"pl_off\":\"OFF\"}");
    } else {
      out(topic("switch", object), "");
    }
    if (isBinary) {
      out(topic("binary_sensor", object),
          "{\"name\":" + jsonText(k.name) + common(object) + ",\"stat_t\":" + state() +
              ",\"val_tpl\":\"{{ 'ON' if value_json.climate.extras." + k.key + " else 'OFF' }}\"}");
    } else {
      out(topic("binary_sensor", object), "");
    }
    if (isSensor) {
      out(topic("sensor", object),
          "{\"name\":" + jsonText(k.name) + common(object) + ",\"stat_t\":" + state() + ",\"val_tpl\":\"" + value +
              " | default('none') }}\"}");
    } else {
      out(topic("sensor", object), "");
    }
    out(topic("number", object), isNumber ? numberEntity(k, *x) : std::string());
    out(topic("select", object), isSelect ? selectEntity(k, *x) : std::string());
  }
};

}  // namespace

bool apiParseObject(const char *json, std::vector<JsonField> &out, std::string &err) {
  out.clear();
  const char *p = json;
  skipSpace(p);
  if (*p != '{') { err = "not a JSON object"; return false; }
  p++;
  skipSpace(p);
  if (*p == '}') {
    p++;
  } else {
    for (;;) {
      JsonField f;
      if (*p != '"') { err = "key expected"; return false; }
      if (!parseString(p, f.key, err)) return false;
      skipSpace(p);
      if (*p != ':') { err = "':' expected"; return false; }
      p++;
      skipSpace(p);
      if (*p == '"') {
        f.type = J_STRING;
        if (!parseString(p, f.value, err)) return false;
      } else {
        const char *start = p;
        while (*p && !strchr(",} \t\r\n", *p)) p++;
        f.value.assign(start, p);
        if (f.value == "true" || f.value == "false") f.type = J_BOOL;
        else if (f.value == "null") f.type = J_NULL;
        else if (isNumber(f.value)) f.type = J_NUMBER;
        else { err = "bad value of " + f.key; return false; }
      }
      if (find(out, f.key)) { err = "key twice: " + f.key; return false; }
      out.push_back(f);
      skipSpace(p);
      if (*p == ',') { p++; skipSpace(p); continue; }
      if (*p == '}') { p++; break; }
      err = "',' or '}' expected";
      return false;
    }
  }
  skipSpace(p);
  if (*p) { err = "text after the object"; return false; }
  return true;
}

// An Origin header is scheme://host[:port], or "null"; a browser leaves the default port out of it and of Host alike.
bool apiOriginAllowed(const char *origin, const char *host) {
  if (!*origin) return true;
  const char *p = strstr(origin, "://");
  if (!p || !*host) return false;
  for (p += 3; *p && *host; p++, host++)
    if (tolower(static_cast<unsigned char>(*p)) != tolower(static_cast<unsigned char>(*host))) return false;
  return !*p && !*host;
}

std::string apiEscape(const std::string &s) {
  std::string o;
  for (char c : s) {
    if (c == '"' || c == '\\') {
      o += '\\';
      o += c;
    } else if (static_cast<unsigned char>(c) < 0x20) {
      char b[8];
      snprintf(b, sizeof(b), "\\u%04x", c);
      o += b;
    } else {
      o += c;
    }
  }
  return o;
}

std::string apiClip(const std::string &s, size_t max) {
  if (s.size() <= max) return s;
  size_t n = max;
  // A byte 10xxxxxx continues a UTF-8 sequence: the cut goes before the first byte of that sequence.
  while (n && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) n--;
  return s.substr(0, n);
}

const char *apiModeName(ClMode m) {
  static const char *const N[] = {"off", "auto", "cool", "dry", "heat", "fan_only"};
  return m <= CL_FAN ? N[m] : "off";
}
const char *apiFanName(ClFan f) {
  static const char *const N[] = {"auto", "low", "medium", "high", "turbo", "quiet"};
  return f <= CF_QUIET ? N[f] : "auto";
}
const char *apiSwingName(ClSwing s) {
  static const char *const N[] = {"off", "vertical", "horizontal", "both"};
  return s <= CS_BOTH ? N[s] : "off";
}

const char *apiCurrentKey(const char *key) {
  static const char *const N[][2] = {{"powlim", "power_limit"},
                                     {"powlim_value", "power_limit_value"},
                                     {"vlouver", "vertical_louver"},
                                     {"hswing", "horizontal_swing"}};
  for (const auto &n : N)
    if (!strcmp(key, n[0])) return n[1];
  return key;
}

int apiModeValue(const std::string &name) {
  std::string s = lower(name);
  if (s == "heat_cool") return CL_AUTO;
  if (s == "fan") return CL_FAN;
  for (int m = CL_OFF; m <= CL_FAN; m++)
    if (s == apiModeName(static_cast<ClMode>(m))) return m;
  return -1;
}

void apiTargetSpan(const AcProtocol &p, float &lo, float &hi) {
  p.targetRange(CL_AUTO, lo, hi);
  for (ClMode m : {CL_COOL, CL_DRY, CL_HEAT, CL_FAN}) {
    float a, b;
    p.targetRange(m, a, b);
    if (a < lo) lo = a;
    if (b > hi) hi = b;
  }
}

std::string apiClimateJson(const char *protocol, bool link, const ClimateState *st, const std::string &extras) {
  if (!protocol || !st) {
    return "{\"protocol\":null,\"link\":false,\"valid\":false,\"mode\":null,\"target\":null,\"fan\":null,"
           "\"swing\":null,\"room\":null,\"outdoor\":null,\"error\":null,\"extras\":{},"
           "\"detail\":\"no protocol active\"}";
  }
  const bool v = st->valid;
  std::string j = "{\"protocol\":" + jsonText(protocol);
  j += std::string(",\"link\":") + boolText(link) + ",\"valid\":" + boolText(v);
  j += ",\"mode\":" + (v ? jsonText(apiModeName(st->mode)) : std::string("null"));
  j += ",\"target\":" + number(st->target);
  j += ",\"fan\":" + (v ? jsonText(apiFanName(st->fan)) : std::string("null"));
  j += ",\"swing\":" + (v ? jsonText(apiSwingName(st->swing)) : std::string("null"));
  j += ",\"room\":" + number(st->room);
  j += ",\"outdoor\":" + number(st->outdoor);
  j += ",\"error\":" + (v ? std::to_string(st->error) : std::string("null"));
  j += ",\"extras\":" + (extras.empty() ? std::string("{}") : extras) + "}";
  return j;
}

std::vector<JsonField> apiExtras(const std::string &extrasJson) {
  std::vector<JsonField> v;
  std::string err;
  if (!apiParseObject(extrasJson.c_str(), v, err)) v.clear();
  return v;
}

std::string apiCapabilitiesJson(const AcProtocol *p, const std::vector<JsonField> &extras) {
  if (!p) return "{\"protocol\":null,\"detail\":\"no protocol active\"}";
  const uint32_t caps = p->caps();
  float lo, hi;
  apiTargetSpan(*p, lo, hi);
  std::string j = "{\"protocol\":" + jsonText(p->name()) + ",\"modes\":" + modeList(caps) +
                  ",\"fan_modes\":" + fanList(caps) + ",\"swing_modes\":" + swingList(caps);
  j += ",\"target\":{\"min\":" + number(lo) + ",\"max\":" + number(hi) +
       ",\"step\":" + ((caps & CAP_HALF_DEG) ? "0.5" : "1") + ",\"modes\":{";
  bool first = true;
  for (ClMode m : modesOf(caps)) {
    if (m == CL_OFF) continue;
    p->targetRange(m, lo, hi);
    j += (first ? "" : ",") + jsonText(apiModeName(m)) + ":[" + number(lo) + "," + number(hi) + "]";
    first = false;
  }
  j += "}}";
  j += std::string(",\"outdoor_temperature\":") + boolText(caps & CAP_OUTDOOR);
  j += std::string(",\"self_clean\":") + boolText(caps & CAP_SELF_CLEAN);
  j += ",\"extras\":[";
  j.reserve(API_CAPABILITIES_RESERVE);  // one allocation for the whole document
  first = true;
  for (const JsonField &f : extras) {
    const char *type = f.type == J_BOOL ? "bool" : f.type == J_NUMBER ? "number" : "string";
    const bool writable = f.type != J_STRING && !p->extraReadOnly(f.key.c_str());
    j += std::string(first ? "" : ",") + "{\"key\":" + jsonText(f.key) + ",\"type\":\"" + type +
         "\",\"writable\":" + boolText(writable);
    const std::string name = extraName(f.key);
    if (!name.empty()) j += ",\"name\":" + jsonText(name);
    ExtraInfo info;
    if (writable && p->extraInfo(f.key.c_str(), info)) j += describe(info);
    j += "}";
    first = false;
  }
  return j + "]}";
}

bool apiParseCommand(const std::vector<JsonField> &in, const AcProtocol &p, const std::vector<JsonField> &extras,
                     int lastMode, ApiCommand &out, std::string &err) {
  out = ApiCommand();
  const uint32_t caps = p.caps();
  int power = -1;
  for (const JsonField &f : in) {
    const std::string &k = f.key;
    const bool text = f.type == J_TEXT;
    if (f.type == J_NULL) { err = "wrong type: " + k; return false; }
    if (k == "mode" || k == "fan" || k == "swing") {
      if (!text && f.type != J_STRING) { err = "wrong type: " + k; return false; }
      int v = k == "mode" ? apiModeValue(f.value) : k == "fan" ? fanValue(f.value) : swingValue(f.value);
      bool has = false;
      if (k == "mode") {
        for (ClMode m : modesOf(caps)) has = has || m == v;
        out.cmd.mode = static_cast<int8_t>(v);
      } else if (k == "fan") {
        for (ClFan x : fansOf(caps)) has = has || x == v;
        out.cmd.fan = static_cast<int8_t>(v);
      } else {
        for (ClSwing x : swingsOf(caps)) has = has || x == v;
        out.cmd.swing = static_cast<int8_t>(v);
      }
      if (!has) { err = "bad " + k; return false; }
      out.hasCmd = true;
    } else if (k == "target" || k == "temperature" || k == "setpoint") {
      if (!text && f.type != J_NUMBER) { err = "wrong type: " + k; return false; }
      char *end = nullptr;
      float t = strtof(f.value.c_str(), &end);
      if (end == f.value.c_str() || *end || !std::isfinite(t)) { err = "bad " + k; return false; }
      out.cmd.target = t;
      out.hasCmd = true;
    } else if (k == "power" && !find(extras, "power")) {
      int on = switchValue(f.value);
      if (!text && f.type != J_BOOL) { err = "wrong type: power"; return false; }
      if (on < 0) { err = "bad power"; return false; }
      power = on;
    } else {
      const JsonField *e = find(extras, k);
      // While the module reports no extras yet, the module itself judges the key.
      if (!e && !extras.empty()) { err = "unknown key " + k; return false; }
      std::string value = f.value;
      if (e) {
        if (e->type == J_STRING || p.extraReadOnly(k.c_str())) { err = "read-only key " + k; return false; }
        // The capabilities list the values of a choice as strings, so a JSON string that is one of them is taken too.
        ExtraInfo info;
        if (f.type == J_STRING && p.extraInfo(k.c_str(), info) && info.kind == EX_CHOICE) {
          bool listed = false;
          for (size_t i = 0; info.options[i]; i++) listed = listed || !strcmp_P(value.c_str(), info.options[i]);
          if (!listed) { err = S("bad value of ") + k; return false; }
        } else if (!text && f.type != e->type) {
          err = "wrong type: " + k;
          return false;
        }
        if (e->type == J_BOOL) {
          int on = switchValue(value);
          if (on < 0) { err = "bad value of " + k; return false; }
          value = on ? "1" : "0";
        }
      } else {
        if (f.type == J_BOOL) value = f.value == "true" ? "1" : "0";
      }
      out.extras.emplace_back(k, value);
    }
  }
  // Both set the fan speed: one of the two would be listed as applied and never be sent.
  if (out.cmd.fan != -1)
    for (const auto &x : out.extras)
      if (x.first == "fan_step") { err = S("fan and fan_step exclude each other"); return false; }
  // Power for a module without a power extra: off is the mode off, on brings back the last mode.
  if (power == 0) {
    out.cmd.mode = CL_OFF;
    out.hasCmd = true;
  } else if (power == 1 && out.cmd.mode == -1) {
    if (p.powerDirect()) {
      out.cmd.power = 1;
    } else {
      // The mode the unit's status carries beside the power flag, else the last one it was seen running in.
      const int mode = p.storedMode() > CL_OFF ? p.storedMode() : lastMode;
      if (mode <= CL_OFF) { err = "power on needs a mode"; return false; }
      out.cmd.mode = static_cast<int8_t>(mode);
    }
    out.hasCmd = true;
  }
  if (!std::isnan(out.cmd.target)) {
    // With a mode in the command its limits apply; else the widest span, and the module judges the mode it is in.
    float lo, hi;
    if (out.cmd.mode > CL_OFF) p.targetRange(static_cast<ClMode>(out.cmd.mode), lo, hi);
    else apiTargetSpan(p, lo, hi);
    if (out.cmd.target < lo || out.cmd.target > hi) {
      err = "target outside " + number(lo) + ".." + number(hi);
      return false;
    }
  }
  if (!out.hasCmd && out.extras.empty()) { err = "no command"; return false; }
  return true;
}

size_t apiStreamSlot(const bool *used, const uint32_t *opened, size_t n) {
  size_t oldest = 0;
  for (size_t i = 0; i < n; i++) {
    if (!used[i]) return i;
    // The difference, not the values, so that the running number may wrap.
    if (static_cast<int32_t>(opened[i] - opened[oldest]) < 0) oldest = i;
  }
  return oldest;
}

size_t apiDiscovery(const DiscoveryInfo &d, DiscoveryEmit emit, void *ctx, size_t first, size_t count) {
  if (d.extras.empty()) return 0;  // no status yet (see api_core.h)
  const Builder b{d, emit, ctx, first, count, 0};
  b.climate();

  const char *degC = "\xC2\xB0" "C";
  b.sensor("ambient", "Ambient temperature", "climate.room", degC, true, true);
  b.sensor("t_outdoor", "Outdoor temperature", "climate.outdoor", degC, true, d.caps & CAP_OUTDOOR);
  b.sensor("error_byte", "Error byte", "climate.error", nullptr, false, true);
  // Entities of firmware 1.0.2 that only the AUX engine has values for.
  b.sensor("t_inbound", "Indoor coil temperature", "t_inbound", degC, true, d.auxSensors);
  b.sensor("t_outbound", "Outdoor coil temperature", "t_outbound", degC, true, d.auxSensors);
  b.sensor("t_compressor", "Compressor temperature", "t_compressor", degC, true, d.auxSensors);
  b.sensor("inverter_power", "Inverter power", "inverter_power", "%", false, d.auxSensors);
  // The weekly self clean, for a module that can start one.
  b.sensor("clean_last", "Last weekly self clean", "self_clean_schedule.last_result", nullptr, false,
           d.caps & CAP_SELF_CLEAN);
  b.cleanSwitch();

  for (const KnownText &t : KNOWN_EXTRAS) {
    KnownText copy;
    memcpy_P(&copy, &t, sizeof(copy));
    b.extra(Known{copy.key, copy.name});
  }
  // A key without a table entry still gets its entity, named by the key.
  for (const JsonField &f : d.extras) {
    if (knownExtra(f.key)) continue;
    const Known k{f.key.c_str(), f.key.c_str()};
    b.extra(k);
  }
  for (const Retired &r : RETIRED_ENTITIES) b.out(b.topic(r.component, d.id + "_" + r.key), "");

  b.out(b.topic("binary_sensor", d.id + "_link"),
        "{\"name\":\"AC link\"" + b.common(d.id + "_link") + ",\"stat_t\":" + b.state() +
            ",\"val_tpl\":\"{{ 'ON' if value_json.climate.link else 'OFF' }}\",\"dev_cla\":\"connectivity\"}");
  return b.n;
}
