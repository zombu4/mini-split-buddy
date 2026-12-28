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
// Parse one object whose values are strings, numbers, booleans or null. Nested objects and arrays, non-ASCII \u
// escapes and text after the closing brace are refused with a reason in err.
bool apiParseObject(const char *json, std::vector<JsonField> &out, std::string &err);
// False if a request with this Origin header may come from another site's page: origin is not empty and its host and
// port differ from the Host header. Used for POST requests.
bool apiOriginAllowed(const char *origin, const char *host);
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
std::string apiClimateJson(const char *protocol, bool link, const ClimateState *st, const std::string &extras);

// The extras of a module as typed fields; empty if the text is not a flat object.
std::vector<JsonField> apiExtras(const std::string &extrasJson);

// The space the capabilities document is built in; the longest one of the modules fits (test_tcl, test_haier).
const size_t API_CAPABILITIES_RESERVE = 2400;
// What the active module can do: modes, fan and swing values, set point limits per mode, extras with their types.
std::string apiCapabilitiesJson(const AcProtocol *p, const std::vector<JsonField> &extras);

// ---------------------------------------------------------------- commands
struct ApiCommand {
  ClimateCommand cmd;
  bool hasCmd = false;                                       // cmd holds at least one field
  std::vector<std::pair<std::string, std::string>> extras;  // for AcProtocol::applyExtra(), in the order given
};
// Turn key / value pairs into a command for module p. Keys: mode, target (also temperature, setpoint), fan, swing,
// power, and the module's extras. extras is apiExtras() of the module now; lastMode is the last ClMode other than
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

// ---------------------------------------------------------------- event stream slots
// The slot of n (at least 1) that a new event client takes: the first unused one, else the one opened longest ago.
// opened[i] is the running number the client in slot i got when it was accepted.
size_t apiStreamSlot(const bool *used, const uint32_t *opened, size_t n);
