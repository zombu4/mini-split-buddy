// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of src/api_core.cpp: the neutral state document, command parsing and the discovery documents,
// with a fake protocol module. Build and run: sh test/native/run.sh
#include "api_core.h"
#include "tpl_dump.h"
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
  bool isBusy = false;
  uint16_t held = 0;  // unfinished()
  bool busy() const override { return isBusy; }
  void numbered(uint16_t seq) override { if (!held) held = seq; }
  uint16_t unfinished() const override { return held; }
  KeyMask failedKeys() const override { return 0; }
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
  bool fixedAuto = false;  // targetFixed() of auto
  bool targetFixed(ClMode m) const override { return fixedAuto && m == CL_AUTO; }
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
  // A module that has not read an error code: null, never 0 and never left out.
  expect(has(apiClimateJson("Midea", true, &s, "{}", 7, 0), "\"outdoor\":null,\"error\":null,\"cmd_seq\":7"),
         "error code not known");
  s.errorKnown = true;
  expect(apiClimateJson("Midea", true, &s, "{\"eco\":true}", 7, 0) ==
             "{\"protocol\":\"Midea\",\"link\":true,\"valid\":true,\"mode\":\"cool\",\"target\":22.5,\"fan\":\"turbo\","
             "\"swing\":\"vertical\",\"room\":24.0,\"outdoor\":null,\"error\":0,\"cmd_seq\":7,\"extras\":{\"eco\":true}}",
         "fixed state");

  const char *modes[] = {"off", "auto", "cool", "dry", "heat", "fan_only"};
  for (int m = CL_OFF; m <= CL_FAN; m++) {
    s.mode = static_cast<ClMode>(m);
    std::string want = std::string("\"mode\":\"") + modes[m] + "\"";
    expect(has(apiClimateJson("Midea", true, &s, "{}", 7, 0), want.c_str()), "every mode");
  }
  const char *fans[] = {"auto", "low", "medium", "high", "turbo", "quiet"};
  for (int f = CF_AUTO; f <= CF_QUIET; f++) {
    s.fan = static_cast<ClFan>(f);
    std::string want = std::string("\"fan\":\"") + fans[f] + "\"";
    expect(has(apiClimateJson("Midea", true, &s, "{}", 7, 0), want.c_str()), "every fan");
  }

  s.valid = false;
  s.target = s.room = NAN;
  expect(apiClimateJson("AUX", false, &s, "", 65535, 0) ==
             "{\"protocol\":\"AUX\",\"link\":false,\"valid\":false,\"mode\":null,\"target\":null,\"fan\":null,"
             "\"swing\":null,\"room\":null,\"outdoor\":null,\"error\":null,\"cmd_seq\":65535,\"extras\":{}}",
         "nothing reported: nulls");
  // The expected text is the document of the no-protocol branch of apiClimateJson() at commit 618f408 (its literal
  // with commandFields(9, 0, nullptr) = ,"cmd_seq":9 put in), compared byte for byte.
  expect(apiClimateJson(nullptr, false, nullptr, "", 9, 0) ==
             "{\"protocol\":null,\"link\":false,\"valid\":false,\"mode\":null,\"target\":null,\"fan\":null,"
             "\"swing\":null,\"room\":null,\"outdoor\":null,\"error\":null,\"cmd_seq\":9,\"extras\":{},"
             "\"detail\":\"no protocol active\"}",
         "no protocol active");

  // "error_keys" names every bit in the order of the keys, beside the neutral fields and never inside the extras.
  s.valid = true;
  const std::string two = apiClimateJson("Midea", true, &s, "{}", 1, keyBit(AK_TARGET) | keyBit(AK_SWING_ANGLE_H));
  expect(has(two, "\"cmd_seq\":1,\"error_keys\":[\"target\",\"swing_angle_h\"],\"extras\":{}}"), "failed keys");
  // "replaced_keys" (Addendum 18): after "error_keys", before "error_seq", present only with a key to name.
  uint16_t numbers[AK_COUNT] = {};
  numbers[AK_TARGET] = 1;
  const std::string rep = apiClimateJson("Midea", true, &s, "{}", 1, keyBit(AK_TARGET) | keyBit(AK_SWING_ANGLE_H),
                                         numbers, keyBit(AK_SWING_ANGLE_H));
  expect(has(rep, "\"error_keys\":[\"target\",\"swing_angle_h\"],\"replaced_keys\":[\"swing_angle_h\"],\"error_seq\":"),
         "replaced keys");
  expect(!has(two, "replaced_keys"), "no replaced keys");
  const char *names[] = {"target", "mode", "fan", "swing", "power", "turbo", "mute", "sleep", "health", "clean",
                         "display", "mildew", "fahrenheit", "power_limit", "power_limit_value", "vertical_louver",
                         "horizontal_louver", "eco", "comfort", "beeper", "vertical_swing_range",
                         "horizontal_swing_range", "fan_step", "quiet", "heat_10c", "lock_remote", "breeze_away",
                         "ionizer", "freeze_protection", "swing_angle_v", "swing_angle_h", "fresh_air", "jet_cool",
                         "outdoor_silent", "ieco", "gear"};
  expect(sizeof(names) / sizeof(*names) == AK_COUNT, "one name for each key");
  for (int i = 0; i < AK_COUNT; i++)
    expect(has(apiClimateJson("Midea", true, &s, "{}", 1, static_cast<KeyMask>(1) << i),
               (std::string("\"error_keys\":[\"") + names[i] + "\"]").c_str()),
           names[i]);

  // Keys above bit 31: in "error_keys", "replaced_keys" and "error_seq", and named by a command's fields.
  uint16_t high[AK_COUNT] = {};
  high[AK_GEAR] = 9;
  const std::string above = apiClimateJson("Midea", true, &s, "{}", 1, keyBit(AK_IECO) | keyBit(AK_GEAR), high,
                                           keyBit(AK_GEAR));
  expect(has(above, "\"error_keys\":[\"ieco\",\"gear\"],\"replaced_keys\":[\"gear\"],\"error_seq\":{\"gear\":9}"),
         "keys above bit 31");
  expect(has(apiClimateJson("Midea", true, &s, "{}", 1, keyBit(AK_GEAR)), "\"error_keys\":[\"gear\"]"),
         "a high key alone");
  std::vector<JsonField> fields;
  std::string problem;
  apiParseObject("{\"gear\":50,\"fresh_air\":0}", fields, problem);
  expect(apiKeysOf(fields) == (keyBit(AK_GEAR) | keyBit(AK_FRESH_AIR)), "the keys of a command above bit 31");
  FailedKeys kept;
  kept.observe(0, 0, 0);
  kept.named(keyBit(AK_GEAR), 5, true);
  kept.observe(0, keyBit(AK_GEAR), 4);
  expect(kept.seq[AK_GEAR] == 5 && !kept.seq[AK_TARGET], "a failure above bit 31 is charged to its command");
}

// A 16 bit number that starts at random, skips 0 and wraps, and the
// finished number that follows it only while nothing is outstanding.
static void testCommandSeq() {
  CommandSeq q;
  q.start(0x12340000u);
  expect(q.last == 1 && q.done == 1, "a random 0 is not taken");
  q.start(0x5555FFFEu);
  expect(q.last == 0xFFFE && q.done == 0xFFFE, "the low 16 bits");
  expect(q.take() == 0xFFFF && q.done == 0xFFFE, "taking is not finishing");
  Fake p;
  p.isBusy = true;
  p.held = 0xFFFF;
  q.poll(&p);
  expect(q.done == 0xFFFE, "the oldest number held keeps it back");
  expect(q.take() == 1, "wraps over 0");
  p.held = 1;
  q.poll(&p);
  expect(q.done == 0xFFFF, "the number before 1 is 65535");
  p.held = 0xFFFF;
  q.poll(&p);
  expect(q.done == 0xFFFF, "it never goes back");
  p.isBusy = false;
  q.poll(&p);
  expect(q.done == 1, "idle: all finished, whatever was held before");
  q.take();
  p.isBusy = true;
  p.held = 0;
  q.poll(&p);
  expect(q.done == 2, "busy with commands without a number only");
  q.take();
  q.poll(nullptr);
  expect(q.done == 3, "no module: what was held is dropped, so finished");
  expect(apiQueuedJson(65535) == "{\"queued\":true,\"seq\":65535}", "the answer");
}

// Round 16 review V6 and V9: "error_seq" and what a stopped module had failed.
static void testFailedKeys() {
  auto keys = [](const char *json) {
    std::vector<JsonField> f;
    std::string err;
    apiParseObject(json, f, err);
    return apiKeysOf(f);
  };
  const uint32_t modePower = keyBit(AK_MODE) | keyBit(AK_POWER);
  expect(keys("{\"mode\":\"cool\"}") == modePower && keys("{\"power\":true}") == modePower, "power and mode name both");
  expect(keys("{\"temperature\":22,\"fan\":\"low\"}") == (keyBit(AK_TARGET) | keyBit(AK_FAN)), "other names of the set point");
  expect(keys("{\"setpoint\":22,\"vlouver\":1}") == (keyBit(AK_TARGET) | keyBit(AK_VERTICAL_LOUVER)), "1.0.2 names");
  expect(keys("{\"hswing\":1}") == keyBit(AK_SWING) && keys("{\"nothing\":1}") == 0, "horizontal swing, unknown");

  FailedKeys f;
  const uint32_t fan = keyBit(AK_FAN);
  f.observe(0, 0, 9);
  f.named(fan, 10, true);
  f.observe(0, fan, 9);
  expect(f.seq[AK_FAN] == 10, "the failure is charged to the newest command of the key");
  // A second client: observed before its command is applied, so the first number stays.
  f.observe(0, fan, 9);
  f.named(fan, 11, true);
  f.observe(0, 0, 10);
  expect(f.seq[AK_FAN] == 10, "a newer command does not hide the older failure");
  f.observe(0, fan, 10);
  expect(f.seq[AK_FAN] == 11, "its own failure takes the place");
  f.named(fan, 0, true);
  f.observe(0, fan, 11);
  expect(f.seq[AK_FAN] == 11, "a command without a number is charged to nothing");
  // A protocol change: the stopped module's keys stay until a command takes them.
  f.named(keyBit(AK_MODE), 12, true);
  f.observe(keyBit(AK_MODE), 0, 11);
  expect(f.carried == keyBit(AK_MODE) && f.seq[AK_MODE] == 12, "carried over a protocol change");
  f.named(keyBit(AK_MODE), 0, false);
  expect(f.carried == keyBit(AK_MODE), "a command that was not taken as a whole keeps it");
  f.named(keyBit(AK_MODE), 13, true);
  expect(f.carried == 0 && f.seq[AK_MODE] == 12, "a newer command takes the name, not the number");
  f.named(0, 268, true);
  expect(f.seq[AK_MODE] == 0 && f.seq[AK_FAN] == 0, "numbers 256 or more behind are forgotten");

  // Round 22 R22-6: "replaced" goes with a key over a protocol change, until a command takes the key.
  FailedKeys r;
  const uint32_t both = fan | keyBit(AK_TARGET);
  r.observe(both, 0, 1, fan);
  expect(r.replaced(0, 0) == fan, "a carried key stays replaced");
  r.observe(0, 0, 1);
  expect(r.replaced(0, 0) == fan && r.replaced(fan, 0) == 0, "until the running module fails it itself");
  expect(r.replaced(keyBit(AK_TARGET), keyBit(AK_TARGET)) == both, "beside the running module's");
  r.named(fan, 0, false);
  expect(r.replaced(0, 0) == fan, "a command not taken as a whole keeps the mark");
  r.named(fan, 2, true);
  expect(r.replaced(0, 0) == 0 && r.carried == keyBit(AK_TARGET), "a newer command ends it");

  // Round 17 review W3: a command that has finished without a failure is charged with no later one.
  FailedKeys g;
  g.named(fan, 20, true);
  g.observe(0, 0, 19);  // not finished yet
  g.observe(0, fan, 19);
  expect(g.seq[AK_FAN] == 20, "a failure before the command is finished is its own");
  g = FailedKeys();
  g.named(fan, 20, true);
  g.observe(0, 0, 20);
  g.observe(0, fan, 40);  // the self clean's restore, days later
  expect(g.seq[AK_FAN] == 0, "a finished command is not charged with a later failure");
  g.named(fan, 65535, true);
  g.observe(0, 0, 1);  // finished, over the wrap
  g.observe(0, fan, 1);
  expect(g.seq[AK_FAN] == 0, "finished over the wrap");
  // The stopped module's keys are a failure too.
  g.named(fan, 30, true);
  g.observe(fan, 0, 30);
  expect(g.seq[AK_FAN] == 30, "dropped by a protocol change");

  uint16_t seq[AK_COUNT] = {};
  seq[AK_MODE] = 41207;
  seq[AK_SWING_ANGLE_H] = 7;
  ClimateState s = {};
  expect(has(apiClimateJson("Midea", true, &s, "{}", 1, 0, seq),
             "\"cmd_seq\":1,\"error_seq\":{\"mode\":41207,\"swing_angle_h\":7},\"extras\":{}}"), "error_seq");
  expect(has(apiClimateJson(nullptr, false, nullptr, "", 1, keyBit(AK_MODE), seq),
             "\"cmd_seq\":1,\"error_keys\":[\"mode\"],\"error_seq\":{\"mode\":41207,"), "without a protocol");
  uint16_t none[AK_COUNT] = {};
  expect(!has(apiClimateJson("Midea", true, &s, "{}", 1, 0, none), "error_seq"), "left out when empty");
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
static void collect(void *, const std::string &topic, const std::string &payload) {
  tplDump(topic, payload);
  published[topic] = payload;
}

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
  expect(has(published["homeassistant/sensor/dev1_clean_last/config"], "self_clean_schedule.restore"),
         "with the restore outcome");
  expect(has(published["homeassistant/climate/dev1/config"], "\"temperature_unit\":\"C\""), "Celsius declared");
  expect(has(published["homeassistant/sensor/dev1_error_byte/config"], "value_json.climate.error"), "error sensor");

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

// "clean_start": only alone, only true; "clean_command" follows CAP_SELF_CLEAN.
static void testCleanStart() {
  Fake p;
  ApiCommand c;
  std::string err;
  expect(parse("{\"clean_start\":true}", p, c, err) && c.cleanStart && !c.hasCmd && c.extras.empty(), "clean start");
  std::vector<JsonField> form{{"clean_start", J_TEXT, "ON"}};
  expect(apiParseCommand(form, p, apiExtras(EXTRAS), -1, c, err) && c.cleanStart, "clean start as a form value");
  expect(!apiHasPowerOrMode(form) && apiKeysOf(form) == 0, "names no setting, no power or mode");
  for (const char *json : {"{\"clean_start\":true,\"mode\":\"off\"}", "{\"power\":false,\"clean_start\":true}",
                           "{\"clean_start\":true,\"bogus\":1}"})
    expect(!parse(json, p, c, err) && err == "clean_start only alone" && !c.cleanStart, json);
  expect(!parse("{\"clean_start\":false}", p, c, err) && err == "bad clean_start" && !c.cleanStart, "false");
  for (const char *json : {"{\"clean_start\":1}", "{\"clean_start\":\"true\"}", "{\"clean_start\":null}"})
    expect(!parse(json, p, c, err) && err == "wrong type: clean_start", json);
  expect(parse("{\"mode\":\"cool\"}", p, c, err) && !c.cleanStart, "another command starts nothing");

  expect(has(apiCapabilitiesJson(&p, {}), "\"self_clean\":false,\"clean_command\":false,"), "no command without it");
  p.capsValue = ALL_CAPS | CAP_SELF_CLEAN;
  expect(has(apiCapabilitiesJson(&p, {}), "\"self_clean\":true,\"clean_command\":true,"), "command with it");
}

// "unit_codes": no key without codes, null while not read, else the numbers; "error" stays null beside them. The
// discovery sensor is there only for a module that has codes, and is no error, problem or alarm entity.
static void testUnitCodes() {
  ClimateState s{};
  s.valid = true;
  s.mode = CL_COOL;
  auto doc = [&](const UnitCodes *u) { return apiClimateJson("TCL", true, &s, "{}", 1, 0, nullptr, 0, u); };
  expect(!has(doc(nullptr), "unit_codes"), "no key for a protocol without codes");
  UnitCodes u{};
  expect(has(doc(&u), "\"error\":null,\"unit_codes\":null,\"cmd_seq\":1"), "not read");
  u.known = true;
  expect(has(doc(&u), "\"error\":null,\"unit_codes\":[],"), "read, none");
  u.bits[0] = 0x03;
  u.bits[5] = 0x04;   // 42
  u.bits[6] = 0x02;   // 49
  u.bits[10] = 0x80;  // 87
  expect(has(doc(&u), "\"error\":null,\"unit_codes\":[0,1,42,49,87],"), "the numbers in ascending order");
  expect(!has(apiClimateJson(nullptr, false, nullptr, "", 1, 0, nullptr, 0, &u), "unit_codes"), "no protocol, no key");

  DiscoveryInfo d;
  d.id = d.base = "dev1";
  d.name = "n";
  d.firmware = "1";
  d.discPrefix = "homeassistant";
  d.protocol = "Haier";
  d.caps = ALL_CAPS;
  d.targetMin = 16.0f;
  d.targetMax = 30.0f;
  d.auxSensors = false;
  d.extras = apiExtras("{\"power\":true}");
  const std::string topic = "homeassistant/sensor/dev1_unit_codes/config";
  published.clear();
  apiDiscovery(d, collect, nullptr);
  expect(published.count(topic) && published[topic].empty(), "no codes: the sensor is removed");
  // hOn and smartAir2 have one protocol name; only the codes tell them apart, and the change publishes again.
  const std::string without = apiDiscoverySignature(d);
  expect(without == apiDiscoverySignature(d), "signature: the same for the same description");
  d.extras = apiExtras("{\"power\":true,\"last_error\":\"x\"}");
  expect(apiDiscoverySignature(d) == without, "signature: last_error does not count");
  ExtraInfo gone;
  extraSwitch(gone, false);
  d.info.emplace_back("power", gone);
  expect(apiDiscoverySignature(d) != without, "signature: availability counts");
  d.info.clear();
  d.extras = apiExtras("{\"power\":true}");
  d.unitCodes = true;
  expect(apiDiscoverySignature(d) != without, "signature: smartAir2 differs from hOn");
  published.clear();
  apiDiscovery(d, collect, nullptr);
  const std::string sensor = published[topic];
  expect(has(sensor, "\"name\":\"Unit code\"") && has(sensor, "value_json.climate.unit_codes") &&
             !has(sensor, "dev_cla"),
         "a plain sensor");
  for (const auto &m : published)
    expect(!has(m.second, "\"dev_cla\":\"problem\""), "no problem sensor");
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
  expect(!has(j, "fixed_modes"), "no fixed_modes where every mode takes a set temperature");
  p.fixedAuto = true;
  expect(has(apiCapabilitiesJson(&p, {}), "\"fan_only\":[17.0,30.0]},\"fixed_modes\":[\"auto\"]},"),
         "fixed_modes inside target");
  p.fixedAuto = false;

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

// The five further Midea controls have discovery entities where the module lists them, and are removed where not.
static void testFurtherControls() {
  DiscoveryInfo d;
  d.id = d.base = "dev1";
  d.name = "n";
  d.firmware = "1";
  d.discPrefix = "homeassistant";
  d.protocol = "Midea";
  d.caps = ALL_CAPS;
  d.targetMin = 16.0f;
  d.targetMax = 30.0f;
  d.auxSensors = false;
  d.extras = apiExtras("{\"eco\":false}");
  published.clear();
  apiDiscovery(d, collect, nullptr);
  for (const char *key : {"fresh_air", "jet_cool", "outdoor_silent", "ieco", "gear"})
    for (const char *component : {"switch", "select", "number", "sensor", "binary_sensor"}) {
      const std::string topic = std::string("homeassistant/") + component + "/dev1_" + key + "/config";
      expect(published.count(topic) && published[topic].empty(), "a control the unit lacks is removed");
    }
  d.extras = apiExtras("{\"jet_cool\":false,\"outdoor_silent\":true,\"ieco\":false}");
  published.clear();
  apiDiscovery(d, collect, nullptr);
  expect(has(published["homeassistant/switch/dev1_jet_cool/config"], "\"name\":\"Jet cool\"") &&
             has(published["homeassistant/switch/dev1_outdoor_silent/config"], "\"name\":\"Quiet outdoor unit\"") &&
             has(published["homeassistant/switch/dev1_ieco/config"], "\"name\":\"iECO\""),
         "the three further switches");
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
             has(select, "\"val_tpl\":\"{% set v = value_json.climate.extras.vertical_louver | string %}"
                         "{% if v == '0' %}swing{% elif v == '7' %}stop{% else %}{{ none }}{% endif %}\""),
         "select entity");
  expect(has(number, "{% set v = value_json.climate.extras.power_limit_value | default(0) %}"
                     "{{ v if v >= 30 and v <= 100 else 'None' }}"),
         "number template without a chained comparison");
  // openHAB up to 4.3 renders with Jinjava: no dict.get() and no chained comparison anywhere.
  for (const auto &m : published) {
    expect(!has(m.second, ".get("), "no .get() in a template");
    expect(!has(m.second, "<="  " (") && !has(m.second, "default('none')"), "no chained comparison, None capitalised");
  }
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

// "online" on the status topic: after a delay of 2 to 8 s, not during a pass, at most once a minute.
static void testRepublish() {
  DiscoveryRepublish r;
  expect(!r.due(1000), "nothing asked");
  r.online(1000, 0, true);
  expect(!r.due(20000), "ignored while a pass is under way");
  r.online(1000, 0, false);
  expect(!r.due(2999) && r.due(3000) && !r.due(3001), "shortest delay, once");
  r.online(30000, 0, false);
  expect(!r.due(40000), "not again within a minute");
  r.online(63000, 6000, false);
  expect(!r.due(70999) && r.due(71000), "longest delay");
  r.online(200000, 6001, false);
  r.online(200100, 3000, false);
  expect(!r.due(201999) && r.due(202000), "a second one keeps the first one's time");
  r.online(0xFFFFFF00u, 0, false);
  expect(!r.due(0xFFFFFFFFu) && r.due(0x000007D0u), "across the wrap of millis()");
  r.online(100000, 0, false);
  r.clear();
  expect(!r.due(200000), "cleared by a new connection");
}

// Fahrenheit systems send converted values: rounded to the unit's step before the limits.
static void testRounding() {
  Fake p;
  ApiCommand c;
  std::string err;
  std::vector<JsonField> in{JsonField{"temperature", J_TEXT, "22.2222"}};
  expect(apiParseCommand(in, p, {}, -1, c, err) && c.cmd.target == 22.0f, "half degree unit: 22.0");
  in[0].value = "23.3333";
  expect(apiParseCommand(in, p, {}, -1, c, err) && c.cmd.target == 23.5f, "half degree unit: 23.5");
  p.capsValue = ALL_CAPS & ~CAP_HALF_DEG;
  in[0].value = "22.2222";
  expect(apiParseCommand(in, p, {}, -1, c, err) && c.cmd.target == 22.0f, "whole degree unit: 22");
  in[0].value = "31.11";
  expect(apiParseCommand(in, p, {}, -1, c, err) && c.cmd.target == 31.0f, "88 F at the upper limit");
  in[0].value = "31.6";
  expect(!apiParseCommand(in, p, {}, -1, c, err), "above the limit after rounding");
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

static void testHost() {
  const char *const taken[] = {"192.0.2.69", "192.168.4.1:80", "203.0.113.7:8443", "255.255.255.255", "192.0.2.1.",
                               "[fe80::1]", "[::1]:8080", "[::ffff:192.0.2.1]", "minisplit-1", "MiniSplit-1:80",
                               "minisplit-1.local", "MINISPLIT-1.LOCAL.", "minisplit-1.local.:81", "minisplit-1."};
  for (const char *host : taken) expect(apiHostAllowed(host, "minisplit-1"), (std::string("Host taken: ") + host).c_str());
  const char *const refused[] = {"", ".", ":80", "attacker.example", "minisplit-1.lan", "minisplit-1.example.com",
                                 "minisplit-1.local.example.com", "minisplit", "minisplit-10", "minisplit-1.loca",
                                 "minisplit-1..", "minisplit-1:", "minisplit-1:80a", ".local", "192.0.2", "192.0.2.69.1",
                                 "192.0.2.256", "192.0.2.1000", "192..2.69", "192.0.2.69.example.com", "fe80::1",
                                 "[fe80::1", "[fe80::1]x", "[fe80::1]:", "[attacker.example]", "[1.2.3.4]"};
  for (const char *host : refused) expect(!apiHostAllowed(host, "minisplit-1"), (std::string("Host refused: ") + host).c_str());
  expect(!apiHostAllowed(".local", "") && !apiHostAllowed("", ""), "no host name set");
  expect(apiHostAllowed("192.0.2.69", ""), "an address needs no name");
  // A stored host name with a dot, as an older build could save one, may be a public DNS name.
  for (const char *host : {"attacker.example", "attacker.example.local", "ATTACKER.EXAMPLE:80"})
    expect(!apiHostAllowed(host, "attacker.example"), (std::string("dotted name refused: ") + host).c_str());
  expect(apiHostAllowed("192.0.2.69", "attacker.example"), "the address beside a dotted name");
}

// The pure parts of the MQTT birth message handling and of the command hooks (mqtt.cpp, apiv1.cpp).
static void testHooks() {
  const uint8_t *on = reinterpret_cast<const uint8_t *>("online");
  const uint8_t *off = reinterpret_cast<const uint8_t *>("offline");
  expect(apiBirthMessage("homeassistant/status", "ha/status", on, 6) == 1, "birth on the default topic");
  expect(apiBirthMessage("ha/status", "ha/status", on, 6) == 1, "birth on the prefix topic");
  expect(apiBirthMessage("ha/status", "ha/status", off, 7) == 0, "offline");
  expect(apiBirthMessage("minisplit/set/power", "ha/status", on, 6) == -1, "another topic");
  expect(apiHasPowerOrMode({JsonField{"power", J_TEXT, "off"}}) &&
             apiHasPowerOrMode({JsonField{"target", J_TEXT, "22"}, JsonField{"mode", J_TEXT, "cool"}}),
         "power and mode");
  expect(!apiHasPowerOrMode({JsonField{"target", J_TEXT, "22"}}) && !apiHasPowerOrMode({}), "other commands");
}

// "indoor_fan" has no Home Assistant entity, and its coming and going publishes nothing again.
static void testIndoorFanDiscovery() {
  DiscoveryInfo d = {};
  d.id = "dev1";
  d.name = "dev1";
  d.firmware = "0";
  d.base = "dev1";
  d.discPrefix = "homeassistant";
  d.protocol = "AUX";
  d.caps = ALL_CAPS;
  d.auxSensors = true;
  d.extras = apiExtras("{\"turbo\":false}");
  const auto sig = apiDiscoverySignature(d);
  std::map<std::string, std::string> published;
  const size_t total = apiDiscovery(d, collect, &published, 0, 1000);
  d.extras = apiExtras("{\"turbo\":false,\"indoor_fan\":0}");
  d.readOnly.push_back("indoor_fan");
  published.clear();
  expect(apiDiscoverySignature(d) == sig, "indoor_fan: same discovery signature");
  expect(apiDiscovery(d, collect, &published, 0, 1000) == total, "indoor_fan: no message of its own");
  for (const auto &m : published)
    expect(!has(m.first, "indoor_fan") && !has(m.second, "indoor_fan"), "indoor_fan: in no discovery message");
}

// A request's object holds 64 fields at most; a module's own text holds what it holds.
static void testFieldLimit() {
  auto object = [](int n) {
    std::string j = "{";
    for (int i = 0; i < n; i++) j += (i ? ",\"k" : "\"k") + std::to_string(i) + "\":1";
    return j + "}";
  };
  std::vector<JsonField> f;
  std::string err;
  expect(apiParseObject(object(64).c_str(), f, err) && f.size() == 64, "64 fields are taken");
  expect(!apiParseObject(object(65).c_str(), f, err) && err == "too many fields", "65 are refused");
  expect(apiExtras(object(70)).size() == 70, "the extras of a module keep them all");
}

int main() {
  testFieldLimit();
  testIndoorFanDiscovery();
  testHooks();
  testOrigin();
  testHost();
  testClip();
  testClimateJson();
  testCommandSeq();
  testFailedKeys();
  testCommands();
  testDiscovery();
  testDiscoveryPasses();
  testDiscoveryControls();
  testFurtherControls();
  testRepublish();
  testRounding();
  testCurrentKeys();
  testStreamSlot();
  testCapabilities();
  testUnitCodes();
  testCleanStart();
  printf("api: %d checks, %d failures\n", checks, fails);
  return fails ? 1 : 0;
}
