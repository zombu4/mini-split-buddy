// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of src/api_core.cpp: the neutral state document, command parsing and the discovery documents,
// with a fake protocol module. Build and run: sh test/native/run.sh
#include "api_core.h"
#include <cstdio>
#include <map>
#include <string>

static int fails = 0, checks = 0;
static void expect(bool ok, const char *what) { checks++; if (!ok) { fails++; printf("FAIL: %s\n", what); } }
static bool has(const std::string &s, const char *part) { return s.find(part) != std::string::npos; }

static const uint32_t ALL_CAPS = CAP_HEAT | CAP_DRY | CAP_FAN_ONLY | CAP_SWING_V | CAP_SWING_H | CAP_HALF_DEG |
                                 CAP_OUTDOOR | CAP_TURBO | CAP_QUIET;

class Fake : public AcProtocol {
 public:
  uint32_t capsValue = ALL_CAPS;
  ClimateState st = {};
  ProtoId id() const override { return PROTO_MIDEA; }
  const char *name() const override { return "Midea"; }
  LineSettings line() const override { return LineSettings{9600, 8, 'N', 1}; }
  void begin() override {}
  void end() override {}
  void loop() override {}
  bool linkUp() const override { return true; }
  const ClimateState &state() const override { return st; }
  uint32_t caps() const override { return capsValue; }
  // Different limits per mode, so that the span (16..31) differs from each of them.
  bool direct = false;  // powerDirect()
  int8_t stored = -1;   // storedMode()
  bool powerDirect() const override { return direct; }
  int8_t storedMode() const override { return stored; }
  void targetRange(ClMode m, float &lo, float &hi) const override {
    lo = m == CL_HEAT ? 16.0f : m == CL_COOL ? 18.0f : 17.0f;
    hi = m == CL_HEAT ? 28.0f : m == CL_COOL ? 31.0f : 30.0f;
  }
  bool extraReadOnly(const char *key) const override { return !strcmp(key, "self_clean"); }
  bool describe = false;  // extraInfo() knows the number and the choice
  bool extraInfo(const char *key, ExtraInfo &out) const override {
    if (!describe) return false;
    if (!strcmp(key, "power_limit_value")) {
      out = ExtraInfo{EX_NUMBER, 30, 100, 1, nullptr, nullptr, "%", true};
      return true;
    }
    if (!strcmp(key, "vertical_louver")) {
      static const char *const V[] = {"0", "7", nullptr};
      static const char *const L[] = {"swing", "stop", nullptr};
      out = ExtraInfo{EX_CHOICE, 0, 0, 0, V, L, "", true};
      return true;
    }
    return false;
  }
  bool apply(const ClimateCommand &, String &) override { return true; }
  void extrasJson(String &out) const override { out = "{}"; }
  bool applyExtra(const String &, const String &, String &) override { return true; }
  size_t probe(uint8_t *, size_t) const override { return 0; }
  bool frameSeen() const override { return false; }
  void setListenOnly(bool) override {}
  void setPaused(bool) override {}
  uint32_t trafficCount() const override { return 0; }
};

static const char *EXTRAS = "{\"eco\":true,\"self_clean\":false,\"vertical_louver\":7,\"last_error\":\"none sent\"}";

static void testClimateJson() {
  ClimateState s = {};
  s.valid = true;
  s.mode = CL_COOL;
  s.target = 22.5f;
  s.fan = CF_TURBO;
  s.swing = CS_VERTICAL;
  s.room = 24.0f;
  s.outdoor = NAN;
  s.error = 0;
  expect(apiClimateJson("Midea", true, &s, "{\"eco\":true}") ==
             "{\"protocol\":\"Midea\",\"link\":true,\"valid\":true,\"mode\":\"cool\",\"target\":22.5,\"fan\":\"turbo\","
             "\"swing\":\"vertical\",\"room\":24.0,\"outdoor\":null,\"error\":0,\"extras\":{\"eco\":true}}",
         "fixed state");

  const char *modes[] = {"off", "auto", "cool", "dry", "heat", "fan_only"};
  for (int m = CL_OFF; m <= CL_FAN; m++) {
    s.mode = static_cast<ClMode>(m);
    std::string want = std::string("\"mode\":\"") + modes[m] + "\"";
    expect(has(apiClimateJson("Midea", true, &s, "{}"), want.c_str()), "every mode");
  }
  const char *fans[] = {"auto", "low", "medium", "high", "turbo", "quiet"};
  for (int f = CF_AUTO; f <= CF_QUIET; f++) {
    s.fan = static_cast<ClFan>(f);
    std::string want = std::string("\"fan\":\"") + fans[f] + "\"";
    expect(has(apiClimateJson("Midea", true, &s, "{}"), want.c_str()), "every fan");
  }

  s.valid = false;
  s.target = s.room = NAN;
  expect(apiClimateJson("AUX", false, &s, "") ==
             "{\"protocol\":\"AUX\",\"link\":false,\"valid\":false,\"mode\":null,\"target\":null,\"fan\":null,"
             "\"swing\":null,\"room\":null,\"outdoor\":null,\"error\":null,\"extras\":{}}",
         "nothing reported: nulls");
  expect(has(apiClimateJson(nullptr, false, nullptr, ""), "\"protocol\":null") &&
             has(apiClimateJson(nullptr, false, nullptr, ""), "\"detail\":\"no protocol active\""),
         "no protocol active");
}

// JSON text -> command; false with err as apiParseObject / apiParseCommand give it.
static bool parse(const char *json, const Fake &p, ApiCommand &c, std::string &err, int lastMode = -1,
                  const char *extras = EXTRAS) {
  std::vector<JsonField> f;
  if (!apiParseObject(json, f, err)) return false;
  return apiParseCommand(f, p, apiExtras(extras), lastMode, c, err);
}

static void testCommands() {
  Fake p;
  ApiCommand c;
  std::string err;
  expect(parse("{\"mode\":\"heat\",\"target\":20.5,\"fan\":\"quiet\",\"swing\":\"both\"}", p, c, err) && c.hasCmd &&
             c.cmd.mode == CL_HEAT && c.cmd.target == 20.5f && c.cmd.fan == CF_QUIET && c.cmd.swing == CS_BOTH &&
             c.extras.empty(),
         "valid command");
  expect(parse("{\"target\":31}", p, c, err) && c.cmd.target == 31.0f, "top of the span without a mode");
  expect(!parse("{\"target\":31.5}", p, c, err) && err == "target outside 16.0..31.0", "above the span");
  expect(!parse("{\"mode\":\"heat\",\"target\":29}", p, c, err) && err == "target outside 16.0..28.0",
         "above the heat limit");
  expect(!parse("{\"mode\":\"cool\",\"target\":17}", p, c, err) && err == "target outside 18.0..31.0",
         "below the cool limit");

  expect(!parse("{\"bogus\":1}", p, c, err) && err == "unknown key bogus", "unknown key");
  expect(!parse("{\"target\":\"22\"}", p, c, err) && err == "wrong type: target", "target as a string");
  expect(!parse("{\"mode\":3}", p, c, err) && err == "wrong type: mode", "mode as a number");
  expect(!parse("{\"eco\":\"on\"}", p, c, err) && err == "wrong type: eco", "switch as a string");
  expect(!parse("{\"mode\":null}", p, c, err) && err == "wrong type: mode", "null");
  expect(!parse("{\"mode\":\"boil\"}", p, c, err) && err == "bad mode", "unknown mode");
  expect(!parse("{\"last_error\":\"x\"}", p, c, err) && err == "read-only key last_error", "a string extra");
  expect(!parse("{\"self_clean\":true}", p, c, err) && err == "read-only key self_clean", "a reading");

  expect(parse("{\"eco\":true,\"vertical_louver\":3}", p, c, err) && !c.hasCmd && c.extras.size() == 2 &&
             c.extras[0].first == "eco" && c.extras[0].second == "1" && c.extras[1].second == "3",
         "extras");

  std::vector<JsonField> form{{"target", J_TEXT, "22"}, {"eco", J_TEXT, "OFF"}, {"fan", J_TEXT, "mute"}};
  expect(apiParseCommand(form, p, apiExtras(EXTRAS), -1, c, err) && c.cmd.target == 22.0f && c.cmd.fan == CF_QUIET &&
             c.extras.size() == 1 && c.extras[0].second == "0",
         "form values");

  expect(parse("{\"power\":false}", p, c, err) && c.cmd.mode == CL_OFF, "power off");
  expect(!parse("{\"power\":true}", p, c, err) && err == "power on needs a mode", "power on, no mode seen");
  expect(parse("{\"power\":true}", p, c, err, CL_COOL) && c.cmd.mode == CL_COOL, "power on: last mode");
  expect(parse("{\"power\":true}", p, c, err, CL_COOL, "{\"power\":false}") && !c.hasCmd && c.extras.size() == 1,
         "a module with its own power setting gets it");
  p.stored = CL_HEAT;
  expect(parse("{\"power\":true}", p, c, err) && c.cmd.mode == CL_HEAT && c.cmd.power == -1,
         "power on: the mode the status carries while off");
  expect(parse("{\"power\":true}", p, c, err, CL_COOL) && c.cmd.mode == CL_HEAT,
         "power on: the status before the mode seen earlier");
  p.stored = -1;
  p.direct = true;
  expect(parse("{\"power\":true}", p, c, err) && c.hasCmd && c.cmd.power == 1 && c.cmd.mode == -1,
         "power on: a module that switches on without a mode");
  expect(parse("{\"power\":true,\"mode\":\"dry\"}", p, c, err) && c.cmd.mode == CL_DRY && c.cmd.power == -1,
         "power on with a mode: the mode switches it on");
  expect(parse("{\"power\":false}", p, c, err) && c.cmd.mode == CL_OFF && c.cmd.power == -1,
         "power off is the mode off");
  p.direct = false;

  p.capsValue = CAP_SWING_V;
  expect(!parse("{\"mode\":\"heat\"}", p, c, err) && err == "bad mode", "no heat without the capability");
  expect(!parse("{\"fan\":\"turbo\"}", p, c, err) && err == "bad fan", "no turbo without the capability");
  expect(!parse("{\"swing\":\"horizontal\"}", p, c, err) && err == "bad swing", "no horizontal swing");

  expect(!parse("{}", p, c, err) && err == "no command", "empty object");
  expect(!parse("{\"mode\":{}}", p, c, err), "nested object");
  expect(!parse("{\"mode\":\"off\"} x", p, c, err) && err == "text after the object", "trailing text");
  expect(!parse("{\"mode\":\"off\",}", p, c, err), "trailing comma");
  expect(!parse("[1]", p, c, err) && err == "not a JSON object", "array");
}

static std::map<std::string, std::string> published;
static void collect(void *, const std::string &topic, const std::string &payload) { published[topic] = payload; }

static void testDiscovery() {
  DiscoveryInfo d;
  d.id = "dev1";
  d.name = "Unit \"A\"";
  d.firmware = "9.9";
  d.base = "dev1";
  d.discPrefix = "homeassistant";
  d.protocol = "Midea";
  d.caps = CAP_HEAT | CAP_SWING_V;
  d.targetMin = 17.0f;
  d.targetMax = 30.0f;
  d.auxSensors = false;
  d.extras = apiExtras("{\"eco\":true,\"self_clean\":false}");
  d.readOnly = {"self_clean"};
  apiDiscovery(d, collect, nullptr);

  const std::string climate = published["homeassistant/climate/dev1/config"];
  expect(has(climate, "\"modes\":[\"off\",\"auto\",\"cool\",\"heat\"]"), "modes from the capabilities");
  expect(has(climate, "\"fan_modes\":[\"auto\",\"low\",\"medium\",\"high\"]"), "no turbo, no quiet");
  expect(has(climate, "\"swing_modes\":[\"off\",\"vertical\"]"), "vertical swing only");
  expect(has(climate, "\"min_temp\":17.0,\"max_temp\":30.0,\"temp_step\":1,"), "limits and step");
  expect(has(climate, "\"name\":\"Unit \\\"A\\\"\""), "device name escaped");
  expect(has(published["homeassistant/switch/dev1_eco/config"], "\"cmd_t\":\"dev1/set/eco\""), "switch");
  expect(has(published["homeassistant/binary_sensor/dev1_self_clean/config"], "value_json.climate.extras.self_clean") &&
             published["homeassistant/switch/dev1_self_clean/config"].empty(),
         "a reading is no switch");
  expect(!published["homeassistant/sensor/dev1_last_error/config"].empty() &&
             published["homeassistant/switch/dev1_last_error/config"].empty(),
         "last_error is a sensor");
  expect(published.count("homeassistant/sensor/dev1_t_outdoor/config") &&
             published["homeassistant/sensor/dev1_t_outdoor/config"].empty() &&
             published["homeassistant/switch/dev1_display/config"].empty() &&
             published["homeassistant/sensor/dev1_t_compressor/config"].empty(),
         "entities the module lacks are removed");

  expect(published["homeassistant/switch/dev1_clean_schedule/config"].empty() &&
             published["homeassistant/sensor/dev1_clean_last/config"].empty(),
         "no self clean entities without the capability");

  d.caps = CAP_HALF_DEG | CAP_OUTDOOR | CAP_SELF_CLEAN;
  d.protocol = "AUX";
  d.auxSensors = true;
  published.clear();
  apiDiscovery(d, collect, nullptr);
  expect(!has(published["homeassistant/climate/dev1/config"], "swing_mode"), "no swing without the capability");
  expect(has(published["homeassistant/climate/dev1/config"], "\"temp_step\":0.5"), "half degrees");
  expect(!published["homeassistant/sensor/dev1_t_outdoor/config"].empty() &&
             has(published["homeassistant/sensor/dev1_t_compressor/config"], "value_json.t_compressor"),
         "outdoor and AUX sensors");
  expect(published["homeassistant/sensor/dev1_last_error/config"].empty(), "AUX has no last_error");
  expect(has(published["homeassistant/switch/dev1_clean_schedule/config"], "\"cmd_t\":\"dev1/set/clean_schedule\"") &&
             has(published["homeassistant/sensor/dev1_clean_last/config"], "value_json.self_clean_schedule.last_result"),
         "self clean switch and last result");

  d.extras = apiExtras("{\"power_limit\":false,\"power_limit_value\":80,\"vertical_louver\":7}");
  published.clear();
  apiDiscovery(d, collect, nullptr);
  expect(has(published["homeassistant/switch/dev1_power_limit/config"], "\"name\":\"Power limit\"") &&
             has(published["homeassistant/sensor/dev1_power_limit_value/config"], "\"name\":\"Power limit value\"") &&
             has(published["homeassistant/sensor/dev1_vertical_louver/config"], "\"name\":\"Vertical louver\""),
         "spelled-out entities");
  expect(published.count("homeassistant/switch/dev1_powlim/config") &&
             published["homeassistant/switch/dev1_powlim/config"].empty() &&
             published.count("homeassistant/sensor/dev1_vlouver/config") &&
             published["homeassistant/sensor/dev1_vlouver/config"].empty() &&
             published.count("homeassistant/binary_sensor/dev1_steri_clean/config") &&
             published["homeassistant/binary_sensor/dev1_steri_clean/config"].empty(),
         "entities under the abbreviated keys are removed");
}

// The command keys of firmware 1.0.2 that are still taken as input.
static void testCurrentKeys() {
  const char *const pairs[][2] = {{"powlim", "power_limit"},
                                  {"powlim_value", "power_limit_value"},
                                  {"vlouver", "vertical_louver"},
                                  {"hswing", "horizontal_swing"},
                                  {"power_limit", "power_limit"},
                                  {"power", "power"}};
  for (const auto &p : pairs) expect(std::string(apiCurrentKey(p[0])) == p[1], p[0]);
}

typedef std::vector<std::pair<std::string, std::string>> Messages;
static void append(void *ctx, const std::string &topic, const std::string &payload) {
  static_cast<Messages *>(ctx)->emplace_back(topic, payload);
}

static void testDiscoveryPasses() {
  DiscoveryInfo d;
  d.id = d.base = "dev1";
  d.name = "n";
  d.firmware = "1";
  d.discPrefix = "homeassistant";
  d.protocol = "AUX";
  d.caps = ALL_CAPS;
  d.targetMin = 16.0f;
  d.targetMax = 32.0f;
  d.auxSensors = true;

  // Before the first status a module's extras are "{}": nothing is published, so nothing is removed either.
  d.extras = apiExtras("{}");
  Messages none;
  expect(apiDiscovery(d, append, &none) == 0 && none.empty(), "no status: discovery publishes nothing");

  d.extras = apiExtras("{\"turbo\":false,\"vertical_louver\":7,\"unlisted\":true}");
  Messages all, parts;
  const size_t total = apiDiscovery(d, append, &all);
  expect(total == all.size() && total > 4, "the count of all messages");
  size_t passes = 0;
  for (size_t first = 0; first < total; first += 4, passes++) {
    const size_t before = parts.size();
    expect(apiDiscovery(d, append, &parts, first, 4) == total, "the count is the same in every pass");
    expect(parts.size() - before == (total - first < 4 ? total - first : 4), "four messages in a pass");
  }
  expect(parts == all && passes == (total + 3) / 4, "the passes give the same messages in the same order");
}

static void testStreamSlot() {
  const bool none[2] = {false, false}, second[2] = {true, false}, both[2] = {true, true};
  const uint32_t order[2] = {7, 3}, wrapped[2] = {0xFFFFFFFFu, 0};
  expect(apiStreamSlot(none, order, 2) == 0, "first free slot");
  expect(apiStreamSlot(second, order, 2) == 1, "free slot before an old client");
  expect(apiStreamSlot(both, order, 2) == 1, "all taken: the oldest");
  expect(apiStreamSlot(both, wrapped, 2) == 0, "oldest across a wrap of the number");
}

static void testCapabilities() {
  Fake p;
  const std::string j = apiCapabilitiesJson(&p, apiExtras(EXTRAS));
  expect(has(j, "\"target\":{\"min\":16.0,\"max\":31.0,\"step\":0.5,"), "span");
  expect(has(j, "\"heat\":[16.0,28.0]") && has(j, "\"cool\":[18.0,31.0]"), "limits per mode");
  expect(has(j, "{\"key\":\"eco\",\"type\":\"bool\",\"writable\":true,\"name\":\"Eco\"}") &&
             has(j, "{\"key\":\"self_clean\",\"type\":\"bool\",\"writable\":false,\"name\":\"Self clean running\"}") &&
             has(j, "{\"key\":\"last_error\",\"type\":\"string\",\"writable\":false,\"name\":\"Last command error\"}"),
         "extras with types and names");
  expect(has(apiCapabilitiesJson(&p, apiExtras("{\"unlisted\":1}")),
             "{\"key\":\"unlisted\",\"type\":\"number\",\"writable\":true}"),
         "a key without a name");
  expect(has(apiCapabilitiesJson(nullptr, {}), "no protocol active"), "no protocol");

  p.describe = true;
  const std::string d = apiCapabilitiesJson(&p, apiExtras("{\"power_limit_value\":80,\"vertical_louver\":7}"));
  expect(has(d, "{\"key\":\"power_limit_value\",\"type\":\"number\",\"writable\":true,"
                "\"name\":\"Power limit value\",\"kind\":\"number\",\"available\":true,\"min\":30,\"max\":100,\"step\":1,\"unit\":\"%\"}"),
         "number described");
  expect(has(d, "{\"key\":\"vertical_louver\",\"type\":\"number\",\"writable\":true,"
                "\"name\":\"Vertical louver\",\"kind\":\"choice\",\"available\":true,\"options\":[\"0\",\"7\"],\"labels\":[\"swing\",\"stop\"]}"),
         "choice described");

  // A choice is listed with string values, so a JSON string that is one of them is taken, as a number still is.
  const char *const EX = "{\"power_limit_value\":80,\"vertical_louver\":7,\"fan_step\":1}";
  ApiCommand c;
  std::string err;
  expect(parse("{\"vertical_louver\":\"7\"}", p, c, err, -1, EX) && c.extras.size() == 1 && c.extras[0].second == "7",
         "choice as a string");
  expect(parse("{\"vertical_louver\":7}", p, c, err, -1, EX), "choice as a number");
  expect(!parse("{\"vertical_louver\":\"3\"}", p, c, err, -1, EX) && err == "bad value of vertical_louver",
         "a string outside the options");
  expect(!parse("{\"power_limit_value\":\"80\"}", p, c, err, -1, EX) && err == "wrong type: power_limit_value",
         "a number setting takes no string");
  expect(!parse("{\"fan\":\"low\",\"fan_step\":2}", p, c, err, -1, EX) && err == "fan and fan_step exclude each other",
         "fan with fan_step");
  expect(parse("{\"fan_step\":2}", p, c, err, -1, EX) && parse("{\"fan\":\"low\"}", p, c, err, -1, EX),
         "each of the two alone");
}

// Number and select entities of described extras, and their removal when the unit does not have the setting.
static void testDiscoveryControls() {
  Fake p;
  p.describe = true;
  DiscoveryInfo d;
  d.id = d.base = "dev1";
  d.name = "n";
  d.firmware = "1";
  d.discPrefix = "homeassistant";
  d.protocol = "AUX";
  d.caps = ALL_CAPS;
  d.targetMin = 16.0f;
  d.targetMax = 32.0f;
  d.auxSensors = true;
  d.extras = apiExtras("{\"power_limit_value\":80,\"vertical_louver\":7}");
  for (const char *k : {"power_limit_value", "vertical_louver"}) {
    ExtraInfo x;
    p.extraInfo(k, x);
    d.info.emplace_back(k, x);
  }
  published.clear();
  apiDiscovery(d, collect, nullptr);
  const std::string number = published["homeassistant/number/dev1_power_limit_value/config"];
  expect(has(number, "\"cmd_t\":\"dev1/set/power_limit_value\"") &&
             has(number, "\"min\":30,\"max\":100,\"step\":1,\"mode\":\"box\",\"unit_of_meas\":\"%\"}"),
         "number entity");
  const std::string select = published["homeassistant/select/dev1_vertical_louver/config"];
  expect(has(select, "\"cmd_t\":\"dev1/set/vertical_louver\"") && has(select, "\"ops\":[\"swing\",\"stop\"]}") &&
             has(select, "\"cmd_tpl\":\"{{ {'swing':'0','stop':'7'}[value] }}\"") &&
             has(select, "{'0':'swing','7':'stop'}.get("),
         "select entity");
  expect(published["homeassistant/sensor/dev1_power_limit_value/config"].empty() &&
             published["homeassistant/sensor/dev1_vertical_louver/config"].empty(),
         "no sensor beside the control");

  for (auto &i : d.info) i.second.available = false;
  published.clear();
  apiDiscovery(d, collect, nullptr);
  for (const char *t : {"homeassistant/number/dev1_power_limit_value/config",
                        "homeassistant/sensor/dev1_power_limit_value/config",
                        "homeassistant/select/dev1_vertical_louver/config",
                        "homeassistant/sensor/dev1_vertical_louver/config"})
    expect(published.count(t) && published[t].empty(), "unavailable setting removed");
}

// The clip used on the MQTT refusal text.
static void testClip() {
  expect(apiClip("mode: refused", 200) == "mode: refused", "a short text is kept");
  expect(apiClip(std::string(1500, 'k'), 200) == std::string(200, 'k'), "a long text is cut");
  expect(apiClip("ab\xC3\xA9", 3) == "ab", "not inside a two-byte sequence");
  expect(apiClip("ab\xC3\xA9x", 4) == "ab\xC3\xA9", "a whole sequence at the end stays");
  expect(apiClip("\xE2\x82\xAC", 2).empty(), "no room for the first sequence");
}

static void testOrigin() {
  expect(apiOriginAllowed("", "device.local"), "no Origin header");
  expect(apiOriginAllowed("http://device.local", "device.local"), "same host");
  expect(apiOriginAllowed("http://Device.local:8080", "device.local:8080"), "same host and port, any case");
  expect(!apiOriginAllowed("http://example.com", "device.local"), "another site");
  expect(!apiOriginAllowed("http://device.local.example.com", "device.local"), "longer name");
  expect(!apiOriginAllowed("http://device", "device.local"), "shorter name");
  expect(!apiOriginAllowed("http://device.local:81", "device.local"), "another port");
  expect(!apiOriginAllowed("null", "device.local"), "opaque origin");
  expect(!apiOriginAllowed("http://", ""), "no Host header");
}

int main() {
  testOrigin();
  testClip();
  testClimateJson();
  testCommands();
  testDiscovery();
  testDiscoveryPasses();
  testDiscoveryControls();
  testCurrentKeys();
  testStreamSlot();
  testCapabilities();
  printf("api: %d checks, %d failures\n", checks, fails);
  return fails ? 1 : 0;
}
