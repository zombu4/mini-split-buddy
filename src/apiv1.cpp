// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// apiv1.cpp - see apiv1.h. The documents and the command parsing are in api_core.cpp.
#include "apiv1.h"
#include "acaux.h"
#include "bridge.h"
#include "cleansched.h"
#include "config.h"
#include "mqtt.h"
#include "protodetect.h"
#include "proto/registry.h"
#include "version.h"
#include "web.h"
#include <WiFiClient.h>
#include <time.h>

// tools/build_id.py passes the git short hash with -DBUILD_ID; without it the compile date and time stand in.
#ifndef BUILD_ID
#define BUILD_ID __DATE__ " " __TIME__
#endif

namespace {

ESP8266WebServer *web = nullptr;
char lastError[64] = "";

// The last mode other than off the unit was seen in, for "power on" on modules without a power setting.
int lastMode = -1;
ProtoId lastModeOf = PROTO_NONE;

// ---------------------------------------------------------------- event streams
const size_t SSE_MAX = 2;
const uint32_t SSE_POLL_MS = 250;        // how often the state is compared with what was sent
const uint32_t SSE_KEEPALIVE_MS = 15000;
const uint32_t SSE_STALL_MS = 30000;     // a client that takes nothing this long is dropped
const uint32_t SSE_WRITE_MS = 50;        // bound of a write; only writes that fit the send buffer are made

struct EventClient {
  WiFiClient client;
  bool used = false;
  String sent;        // state document of the last event
  uint32_t lastMs = 0;  // last successful write
  uint32_t opened = 0;  // running number of the client, to find the oldest
};
EventClient streams[SSE_MAX];
uint32_t streamsOpened = 0;
uint32_t sseMs = 0;

void dropStream(EventClient &s) {
  s.client.stop(1);  // waits at most 1 ms for unacknowledged data
  s.client = WiFiClient();
  s.used = false;
  s.sent = String();
}

// Write data if the send buffer takes all of it, so that loop() does not wait for a slow client. False if nothing
// was written; a client that took only a part is dropped.
bool streamWrite(EventClient &s, const String &data) {
  if (s.client.availableForWrite() < static_cast<int>(data.length())) return false;
  if (s.client.write(reinterpret_cast<const uint8_t *>(data.c_str()), data.length()) != data.length()) {
    dropStream(s);
    return false;
  }
  s.lastMs = millis();
  return true;
}

void serveStreams() {
  uint32_t now = millis();
  if (now - sseMs < SSE_POLL_MS) return;
  sseMs = now;
  String state;
  for (EventClient &s : streams) {
    if (!s.used) continue;
    if (!s.client.connected() || now - s.lastMs >= SSE_STALL_MS) {
      dropStream(s);
      continue;
    }
    if (!state.length()) state = climateJson();
    if (state != s.sent) {
      if (streamWrite(s, "event: state\ndata: " + state + "\n\n")) s.sent = state;
    } else if (now - s.lastMs >= SSE_KEEPALIVE_MS) {
      streamWrite(s, F(": keep-alive\n\n"));  // a comment line
    }
  }
}

// ---------------------------------------------------------------- commands
std::vector<JsonField> extrasOf(const AcProtocol &p) {
  String x;
  p.extrasJson(x);
  return apiExtras(x.c_str());
}

// The module that may take a command now; nullptr with the reason in err.
AcProtocol *commandTarget(String &err) {
  if (gBootMode != BOOT_NORMAL) { err = F("safe mode"); return nullptr; }
  AcProtocol *p = apiProtocol();
  if (!p) {
    err = detectRunning() ? F("protocol detection running") : F("no protocol active");
    return nullptr;
  }
  if (bridgeEnginePaused()) { err = F("TCP bridge connected"); return nullptr; }
  if (!p->linkUp()) { err = F("no status from the unit"); return nullptr; }
  return p;
}

int finish(int status, const String &err) {
  if (status == 200) {
    lastError[0] = 0;
    mqttPublishStateSoon();
  } else {
    strncpy(lastError, err.c_str(), sizeof(lastError) - 1);
    lastError[sizeof(lastError) - 1] = 0;
  }
  return status;
}

// Parse fields for module p and apply them: the neutral fields in one apply(), then the extras in the order given.
// applied lists what was taken before a refusal.
int execute(AcProtocol &p, const std::vector<JsonField> &fields, String &err, String &applied) {
  ApiCommand c;
  std::string why;
  if (!apiParseCommand(fields, p, extrasOf(p), lastModeOf == p.id() ? lastMode : -1, c, why)) {
    err = why.c_str();
    return 400;
  }
  if (c.hasCmd) {
    if (!p.apply(c.cmd, err)) return 409;
    applied = F("state");
  }
  for (const auto &x : c.extras) {
    if (!p.applyExtra(String(x.first.c_str()), String(x.second.c_str()), err)) return 409;
    if (applied.length()) applied += ',';
    applied += x.first.c_str();
  }
  return 200;
}

// ---------------------------------------------------------------- handlers
void sendJson(int status, const std::string &body) { web->send(status, F("application/json"), body.c_str()); }

void handleInfo() {
  if (!webAuthOk()) return;
  const AcProtocol *p = apiProtocol();
  std::string j = "{\"name\":\"" + apiEscape(cfg.hostname) + "\",\"firmware\":\"" FW_VERSION "\",\"build_id\":\"" +
                  apiEscape(BUILD_ID) + "\"";
  j += ",\"copyright\":\"" FW_COPYRIGHT "\"";  // no quote or backslash in it: nothing to escape
  // Kept in flash; String copies it to RAM for this reply. No quote or backslash in it either (version.h).
  j += String(F(",\"library_notice\":\"" FW_LIBRARY_NOTICE "\"")).c_str();
  j += ",\"protocol\":" + (p ? "\"" + std::string(p->name()) + "\"" : std::string("null"));
  j += std::string(",\"detected\":") + (p && cfg.proto_detected == 1 && cfg.protocol == p->id() ? "true" : "false");
  j += std::string(",\"detecting\":") + (detectRunning() ? "true" : "false");
  j += ",\"detect\":\"" + apiEscape(detectStatus().c_str()) + "\"";
  j += ",\"last_command_error\":\"" + apiEscape(lastError) + "\"";
  j += ",\"update_free\":" + std::to_string(updateRoom());  // what the upload check takes (web.cpp)
  // The running sketch and the real chip size (cores/esp8266/Esp.cpp:591-621 and :289-292).
  j += ",\"sketch_size\":" + std::to_string(ESP.getSketchSize());
  j += ",\"flash_size\":" + std::to_string(ESP.getFlashChipRealSize());
  j += ",\"self_clean_schedule\":" + cleanScheduler().json(cfg, time(nullptr), p) + "}";
  sendJson(200, j);
}

void handleState() {
  if (webAuthOk()) web->send(200, F("application/json"), climateJson());
}

void handleCapabilities() {
  if (!webAuthOk()) return;
  const AcProtocol *p = apiProtocol();
  sendJson(200, apiCapabilitiesJson(p, p ? extrasOf(*p) : std::vector<JsonField>()));
}

void handleCommand() {
  if (!webAuthOk()) return;
  String err, applied;
  std::vector<JsonField> fields;
  // A body that starts with a brace is JSON, whatever content type it came with; else the form fields count.
  String body = web->arg(F("plain"));
  body.trim();
  if (body.startsWith("{")) {
    std::string why;
    if (!apiParseObject(body.c_str(), fields, why)) {
      sendJson(400, "{\"error\":\"" + apiEscape(why) + "\"}");
      return;
    }
  } else {
    for (int i = 0; i < web->args(); i++) {
      if (web->argName(i) == "plain") continue;
      fields.push_back(JsonField{web->argName(i).c_str(), J_TEXT, web->arg(i).c_str()});
    }
  }
  int status = 409;
  if (AcProtocol *p = commandTarget(err)) status = execute(*p, fields, err, applied);
  finish(status, err);
  if (status == 200) {
    sendJson(200, "{\"queued\":true}");
    return;
  }
  std::string j = "{\"error\":\"" + apiEscape(err.c_str()) + "\"";
  if (applied.length()) j += ",\"applied\":\"" + apiEscape(applied.c_str()) + "\"";
  sendJson(status, j + "}");
}

// The connection is kept: the server lets go of its handle after the handler, this copy keeps it open. With every
// slot taken the oldest client makes room: a client that vanished without closing would else hold its slot until
// the stall time is over.
void handleEvents() {
  if (!webAuthOk()) return;
  bool used[SSE_MAX];
  uint32_t opened[SSE_MAX];
  for (size_t i = 0; i < SSE_MAX; i++) {
    if (streams[i].used && !streams[i].client.connected()) dropStream(streams[i]);
    used[i] = streams[i].used;
    opened[i] = streams[i].opened;
  }
  EventClient &slot = streams[apiStreamSlot(used, opened, SSE_MAX)];
  if (slot.used) dropStream(slot);
  slot.client = web->client();
  slot.client.setTimeout(SSE_WRITE_MS);
  slot.client.setNoDelay(true);
  slot.used = true;
  slot.opened = ++streamsOpened;
  slot.sent = String();
  slot.lastMs = millis();
  // A client that did not get the header cannot read events. retry is the time in ms an EventSource waits before it
  // reconnects (https://html.spec.whatwg.org/multipage/server-sent-events.html): with more clients than slots each
  // new connection closes the oldest, and this keeps the closed one from coming straight back.
  if (!streamWrite(slot, F("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-cache\r\n"
                           "Connection: close\r\n\r\nretry: 30000\n\n")))
    dropStream(slot);
}

}  // namespace

const char *apiBuildId() { return BUILD_ID; }

AcProtocol *apiProtocol() { return detectRunning() ? nullptr : protoActive(); }

String climateJson() {
  const AcProtocol *p = apiProtocol();
  if (!p) return String(apiClimateJson(nullptr, false, nullptr, "").c_str());
  String x;
  p->extrasJson(x);
  return String(apiClimateJson(p->name(), p->linkUp(), &p->state(), x.c_str()).c_str());
}

int apiKeyCommand(const std::vector<JsonField> &fields, String &err) {
  AcProtocol *p = commandTarget(err);
  if (!p) return finish(409, err);
  if (fields.empty()) {
    err = F("no command");
    return finish(400, err);
  }
  if (p->id() != PROTO_AUX) {
    String applied;
    return finish(execute(*p, fields, err, applied), err);
  }
  // AUX: every key of the 1.0.2 API, several of them in one set command.
  AcCommand c;
  for (const JsonField &f : fields) {
    String key = f.key == "target" ? String(F("temperature")) : String(f.key.c_str());
    if (!parseCommandField(key, String(f.value.c_str()), c, err)) return finish(400, err);
  }
  if (!auxQueueCommand(c, err)) return finish(409, err);
  return finish(200, err);
}

const char *apiLastError() { return lastError; }

void apiBegin(ESP8266WebServer &s) {
  web = &s;
  s.on("/api/v1/info", HTTP_GET, handleInfo);
  s.on("/api/v1/state", HTTP_GET, handleState);
  s.on("/api/v1/capabilities", HTTP_GET, handleCapabilities);
  s.on("/api/v1/command", HTTP_POST, handleCommand);
  s.on("/api/v1/events", HTTP_GET, handleEvents);
}

void apiLoop() {
  if (const AcProtocol *p = apiProtocol()) {
    const ClimateState &st = p->state();
    if (st.valid && st.mode != CL_OFF) {
      lastMode = st.mode;
      lastModeOf = p->id();
    }
  }
  serveStreams();
}

void apiStop() {
  for (EventClient &s : streams)
    if (s.used) dropStream(s);
}
