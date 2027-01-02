// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// api_core.h - the protocol-independent part of the v1 API: names, JSON documents, command parsing and Home
// Assistant discovery. It uses only protocol.h and the C++ library (no network, no UART), so the host tests
// compile it as it is. apiv1.cpp connects it to the web server, SSE and the running module; mqtt.cpp publishes
// the discovery documents.
#pragma once
#include "proto/protocol.h"
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

// ---------------------------------------------------------------- flat JSON objects
// J_TEXT is a value from a form or an MQTT payload: it has no JSON type and is read as whatever the key needs.
enum JType : uint8_t { J_STRING, J_NUMBER, J_BOOL, J_NULL, J_TEXT };
struct JsonField {
  std::string key;
  JType type;
  std::string value;  // a string without quotes and escapes; a number or true / false / null as written
};
// The most fields a request's object may hold, as many as the web server takes of a form (lib/MsbWebServer,
// MsbLimits.h): each one is allocated with operator new, which restarts the dongle when it fails.
const size_t API_MAX_FIELDS = 64;
// Parse one object whose values are strings, numbers, booleans or null. Nested objects and arrays, non-ASCII \u
// escapes, text after the closing brace and more than maxFields fields are refused with a reason in err.
bool apiParseObject(const char *json, std::vector<JsonField> &out, std::string &err,
                    size_t maxFields = API_MAX_FIELDS);
// False if a request with this Origin header may come from another site's page: origin is not empty and its host and
// port differ from the Host header. Used for POST requests.
bool apiOriginAllowed(const char *origin, const char *host);
// True if a Host header names this dongle: an IPv4 address in dotted form, an IPv6 address in brackets, name, or
// name.local. A port and one trailing dot do not count, letters compare without case. Used for every POST request.
bool apiHostAllowed(const char *host, const char *name);
std::string apiEscape(const std::string &s);  // for use between the quotes of a JSON string
// s cut to max bytes at most, not inside a UTF-8 sequence: for a message that has to fit a fixed buffer.
std::string apiClip(const std::string &s, size_t max);

// ---------------------------------------------------------------- neutral names
const char *apiModeName(ClMode m);    // off auto cool dry heat fan_only
const char *apiFanName(ClFan f);      // auto low medium high turbo quiet
const char *apiSwingName(ClSwing s);  // off vertical horizontal both
int apiModeValue(const std::string &name);  // ClMode, -1 if unknown; also heat_cool (auto) and fan (fan_only)
// The spelled-out name of a command key that firmware 1.0.2 abbreviated (powlim, powlim_value, vlouver, hswing);
// any other key is returned as it is. For the 1.0.2 command route and the MQTT command topics.
const char *apiCurrentKey(const char *key);

// ---------------------------------------------------------------- documents
// The set point limits over every mode of the module: the lowest minimum and the highest maximum.
void apiTargetSpan(const AcProtocol &p, float &lo, float &hi);

// The neutral state document. protocol is nullptr while no module is active (st is then not read); extras is the
// module's extrasJson() text. Values the unit has not reported are null.
// cmdSeq is "cmd_seq" (CommandSeq::done below) and failedKeys the module's failedKeys(), given as "error_keys" and
// left out when 0. replacedKeys is the module's replacedKeys(), given as "replaced_keys": those of "error_keys" that a
// later command turned off or overwrote. errorSeq is FailedKeys::seq below, given as "error_seq" and left out while it names nothing. All
// stand beside the neutral fields, not in extras, so that they get no discovery entity.
// protocol goes between quotes as it is: it must be a short fixed literal that needs no JSON escaping. The only
// values are the name() of the four modules, which test_detect.cpp checks.
std::string apiClimateJson(const char *protocol, bool link, const ClimateState *st, const std::string &extras,
                           uint16_t cmdSeq, KeyMask failedKeys, const uint16_t *errorSeq = nullptr,
                           KeyMask replacedKeys = 0
                           // "unit_codes" after "error": null while not known, else the numbers. No key without codes.
                           , const UnitCodes *codes = nullptr
                           );

// ---------------------------------------------------------------- command identity
// Every accepted POST /api/v1/command gets a 16 bit number.
// done is the newest number up to which the module has finished every command: the number before the oldest one it
// still holds, or last when it holds none. So commands merged into one frame finish together, a held write keeps done
// below its own number, and an unbroken stream of commands does not stop it. 0 is never a number.
struct CommandSeq {
  uint16_t last = 1, done = 1;
  void start(uint32_t random);  // at boot: a random first number, so that a restart is not taken for an old count
  uint16_t take();              // the number of the command just accepted
  void poll(const AcProtocol *p);  // p is nullptr while no module takes commands; done never goes back
};
// The settings the fields of a command name, as keyBit()s. "power" and "mode" are one setting, so each names both.
KeyMask apiKeysOf(const std::vector<JsonField> &fields);

// What became of the settings, kept beside the modules: a protocol change does not lose it, and a second client that
// commands the same setting does not hide the first one's failure (round 16 review V6, V9).
struct FailedKeys {
  KeyMask carried = 0;            // what a module that has stopped since had failed
  KeyMask carriedReplaced = 0;    // those of carried that the module had as replaced
  uint16_t post[AK_COUNT] = {};   // the number of the newest command that named the key, 0 = a command without one
  uint16_t seq[AK_COUNT] = {};    // "error_seq": the number of the newest numbered command of the key that failed
  // dropped: the failedKeys() of modules that have stopped since the last call; live: those of the running one. To be
  // called before a command is applied, so that a failure is charged to the command before it. done: CommandSeq::done
  // of an earlier pass; a command it has reached whose key has not failed by now is forgotten and charged with nothing.
  // droppedReplaced: the replacedKeys() of the stopped modules, a part of dropped.
  void observe(KeyMask dropped, KeyMask live, uint16_t done, KeyMask droppedReplaced = 0);
  // "replaced_keys": those of the running module (its failedKeys() and replacedKeys()), and those carried over for the
  // keys it has not failed itself.
  KeyMask replaced(KeyMask liveFailed, KeyMask liveReplaced) const {
    return liveReplaced | (carriedReplaced & ~liveFailed);
  }
  // A command with the number n (0: none) named keys. accepted: it was taken as a whole.
  void named(KeyMask keys, uint16_t n, bool accepted);
};

// The answer to an accepted command.
std::string apiQueuedJson(uint16_t seq);

// The extras of a module as typed fields; empty if the text is not a flat object.
std::vector<JsonField> apiExtras(const std::string &extrasJson);

// The space the capabilities document is built in; the longest one of the modules fits (test_midea, test_tcl,
// test_haier).
const size_t API_CAPABILITIES_RESERVE = 3072;  // a Midea unit with every control
// What the active module can do: modes, fan and swing values, set point limits per mode, extras with their types.
std::string apiCapabilitiesJson(const AcProtocol *p, const std::vector<JsonField> &extras);

// ---------------------------------------------------------------- commands
struct ApiCommand {
  ClimateCommand cmd;
  bool hasCmd = false;                                       // cmd holds at least one field
  std::vector<std::pair<std::string, std::string>> extras;  // for AcProtocol::applyExtra(), in the order given
  bool cleanStart = false;  // "clean_start": for AcProtocol::startSelfClean(); nothing else is set then
};
// Turn key / value pairs into a command for module p. Keys: mode, target (also temperature, setpoint), fan, swing,
// power, and the module's extras. "clean_start" with the value true, only alone, sets cleanStart; whether the unit can
// is for the module to say. extras is apiExtras() of the module now; lastMode is the last ClMode other than
// CL_OFF the unit was seen in, -1 if none. Power on without a mode: a module with a power extra or powerDirect()
// gets it as it is; else the mode is the module's storedMode(), else lastMode, else the command is refused.
// False with a reason in err: unknown or read-only key, wrong type, unknown value, set point outside the module's
// limits.
bool apiParseCommand(const std::vector<JsonField> &in, const AcProtocol &p, const std::vector<JsonField> &extras,
                     int lastMode, ApiCommand &out, std::string &err);

// ---------------------------------------------------------------- Home Assistant discovery
struct DiscoveryInfo {
  std::string id;          // object id and unique id prefix
  std::string name;        // device name
  std::string firmware;    // firmware version
  std::string base;        // topic prefix of the dongle, without the trailing slash
  std::string discPrefix;  // discovery prefix, e.g. homeassistant
  const char *protocol;    // name of the active module
  uint32_t caps;           // CAP_* bits
  float targetMin, targetMax;
  bool auxSensors;         // the AUX engine's coil and compressor temperatures and inverter power are in the state
  bool unitCodes = false;  // the module has unit codes (AcProtocol::unitCodes), and the state has "unit_codes"
  std::vector<JsonField> extras;
  std::vector<std::string> readOnly;  // keys of extras that cannot be written
  // The module's extraInfo() of the extras it describes.
  std::vector<std::pair<std::string, ExtraInfo>> info;
};
// One retained message per entity. An empty payload removes an entity this module does not have.
typedef void (*DiscoveryEmit)(void *ctx, const std::string &topic, const std::string &payload);
// The messages are numbered from 0 in a fixed order; those numbered first .. first + count - 1 go to emit, so a
// caller can spread them over several passes. Returns how many there are in all. There are none while d.extras is
// empty: a module's extras are "{}" until the unit has reported its status, and only then is it known which
// entities the module has and which are to be removed.
size_t apiDiscovery(const DiscoveryInfo &d, DiscoveryEmit emit, void *ctx, size_t first = 0,
                    size_t count = static_cast<size_t>(-1));

// What the discovery documents are built from, as one text: they are published again when it changes. It reads
// protocol, caps, the set point limits, unitCodes, extras and info of d. last_error is left out: it comes and goes.
std::string apiDiscoverySignature(const DiscoveryInfo &d);

// Home Assistant and openHAB publish "online" on <discovery prefix>/status (openHAB: always homeassistant/status)
// when they start or scan, and the dongle then publishes its discovery again. Not while a pass is under way, at most
// once a minute, and after a random delay of 2 to 8 s so that several dongles do not all publish at once.
static const uint32_t REPUBLISH_MIN_MS = 60000, REPUBLISH_DELAY_MIN_MS = 2000, REPUBLISH_DELAY_MAX_MS = 8000;
class DiscoveryRepublish {
 public:
  void online(uint32_t now, uint32_t random, bool passRunning);
  bool due(uint32_t now);  // true once when the delay of a taken "online" is over
  void clear() { pending_ = false; }

 private:
  bool pending_ = false, done_ = false;
  uint32_t at_ = 0, last_ = 0;
};

// Home Assistant's birth message. -1: topic is neither "homeassistant/status" nor prefixStatus; 1: it is and the
// payload is "online"; else 0.
int apiBirthMessage(const char *topic, const char *prefixStatus, const uint8_t *payload, size_t len);

// True if one of the fields is a power or mode command.
bool apiHasPowerOrMode(const std::vector<JsonField> &fields);

// ---------------------------------------------------------------- event stream slots
// The slot of n (at least 1) that a new event client takes: the first unused one, else the one opened longest ago.
// opened[i] is the running number the client in slot i got when it was accepted.
size_t apiStreamSlot(const bool *used, const uint32_t *opened, size_t n);
