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
#include "vault.h"
#include "online.h"
#include "signing.h"
#include "hal/net.h"
#include "hal/rng.h"
#include "hal/sys.h"
#include "hal/tls.h"
#include "hal/wallclock.h"

// tools/build_id.py passes the git short hash with -DBUILD_ID; without it the compile date and time stand in.
#ifndef BUILD_ID
#define BUILD_ID __DATE__ " " __TIME__
#endif

namespace {

hal::http::Server *web = nullptr;
char lastError[64] = "";
// The numbers of the accepted POSTs to /api/v1/command (api_core.h). MQTT, /api/cmd and the self clean take none:
// they only keep the module busy.
CommandSeq commandSeq;
FailedKeys failedSettings;  // "error_seq", and what stopped modules had failed

// Takes note of what has failed by now; before every command is applied and on every pass of apiLoop().
void observeFailures() {
  const AcProtocol *p = protoActive();
  KeyMask droppedReplaced;
  const KeyMask dropped = protoDroppedKeys(&droppedReplaced);
  failedSettings.observe(dropped, p ? p->failedKeys() : 0, commandSeq.done, droppedReplaced);
}

// The last mode other than off the unit was seen in, for "power on" on modules without a power setting.
int lastMode = -1;
ProtoId lastModeOf = PROTO_NONE;

// ---------------------------------------------------------------- event streams
const size_t SSE_MAX = 2;
const uint32_t SSE_POLL_MS = 250;        // how often the state is compared with what was sent
const uint32_t SSE_KEEPALIVE_MS = 15000;
const uint32_t SSE_STALL_MS = 30000;     // a client that has not taken its text this long after it was due is dropped
// The longest write() waits where lwIP has no memory for the bytes although the send buffer has room for them
// (ClientContext.h, _write_from_source). A write of at most availableForWrite() bytes does not wait otherwise.
const uint32_t SSE_WRITE_MS = 1;
const char SSE_COMMENT[] = ": keep-alive\n\n";

struct EventClient {
  hal::net::TcpClient client;
  bool used = false;
  String text;        // what is being sent, or was sent last: the response header, or an event and the keep-alive after it
  size_t off = 0;     // how much of text the send buffer has taken
  uint32_t lastMs = 0;  // when text became the one to send, or went out completely
  uint32_t opened = 0;  // running number of the client, to find the oldest
};
EventClient streams[SSE_MAX];
uint32_t streamsOpened = 0;
uint32_t sseMs = 0;
bool held = false;  // apiHoldStreams() has held the streams and serveStreams() has not run since

// freeing: before an update, the memory of the connection is wanted back: it is reset, so that no control block stays to
// wait for the peer (tls_budget.h counts nothing for a stream). Else it is closed without waiting.
void dropStream(EventClient &s, bool freeing = false) {
  if (freeing) hal::net::abortFreeing(s.client);
  else hal::net::stopWithin(s.client, 1);  // waits at most 1 ms for unacknowledged data
  s.client = hal::net::TcpClient();
  s.used = false;
  s.text = String();
  s.off = 0;
}

// Hands the send buffer as much of the unsent rest as it has room for, so that loop() does not wait for a slow
// client. A rest stays in text for a later pass; what the buffer took is in the stream, so nothing is sent twice.
// lastMs: when the last text became the one to send, or went out completely.
void pumpStream(EventClient &s, uint32_t now) {
  const size_t left = s.text.length() - s.off;
  const size_t room = left ? hal::net::availableForWrite(s.client) : 0;
  if (!room) return;
  s.off += s.client.write(reinterpret_cast<const uint8_t *>(s.text.c_str()) + s.off, std::min(room, left));
  if (s.off == s.text.length()) s.lastMs = now;
}

// The time a stream was held does not count against SSE_STALL_MS.
void restartStreamClocks() {
  const uint32_t now = millis();
  for (EventClient &s : streams)
    if (s.used) s.lastMs = now;
}

// While an online check runs: the streams stay open, and nothing is put together or written for them.
void apiHoldStreams() {
  held = true;
  restartStreamClocks();
}

// Every pass: the rests. Every SSE_POLL_MS: a client that has no rest gets the state if it has changed, else the
// keep-alive when it is due. A client that has not taken its text SSE_STALL_MS after lastMs is closed.
void serveStreams() {
  // Once more on the first pass behind a hold: the job's last step may have taken long.
  if (held) {
    held = false;
    restartStreamClocks();
  }
  const uint32_t now = millis();
  for (EventClient &s : streams) {
    if (!s.used) continue;
    if (!s.client.connected() || now - s.lastMs >= SSE_STALL_MS) dropStream(s);
    else pumpStream(s, now);
  }
  if (now - sseMs < SSE_POLL_MS) return;
  sseMs = now;
  // The event of this state is put together only for a client that does not have it yet.
  static const char HEAD[] = "event: state\ndata: ";
  const size_t head = sizeof(HEAD) - 1;
  String state;
  for (EventClient &s : streams) {
    if (!s.used || s.off < s.text.length()) continue;
    if (!state.length()) state = climateJson();
    const size_t n = state.length();
    const char *had = s.text.c_str();
    if (s.text.length() < head + n + 2 || strncmp(had, HEAD, head) || strncmp(had + head, state.c_str(), n) ||
        strncmp(had + head + n, "\n\n", 2)) {
      s.text = HEAD + state + "\n\n";
      s.off = 0;
    } else if (now - s.lastMs >= SSE_KEEPALIVE_MS) {
      // A comment line. It is kept behind the event, which still says what the client has.
      if (!s.text.endsWith(SSE_COMMENT) && !s.text.concat(SSE_COMMENT)) continue;
      s.off = s.text.length() - (sizeof(SSE_COMMENT) - 1);
    } else {
      continue;
    }
    s.lastMs = now;
    pumpStream(s, now);
  }
}

// ---------------------------------------------------------------- commands
// Tells the self clean scheduler of a command of a user (cleansched.h, userCommand).
void noteUserCommand(const std::vector<JsonField> &fields, bool accepted) {
  cleanScheduler().userCommand(apiHasPowerOrMode(fields), accepted);
}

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
  if (c.cleanStart) {
    if (!p.startSelfClean(err)) return 409;
    applied = F("clean_start");
    return 200;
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
  j += ",\"update_free\":" + std::to_string(updateRoom());  // what the upload check takes (upload.cpp)
  onlineAppendInfo(j);
  signingAppendInfo(j);
  // The running sketch and the real chip size (hal/sys.h).
  j += ",\"sketch_size\":" + std::to_string(hal::sys::sketchSize());
  j += ",\"flash_size\":" + std::to_string(hal::sys::flashChipSize());
  j += std::string(",\"flash_layout\":\"4m\",\"vault\":\"") + vaultStateName() + "\"";
  j += ",\"self_clean_schedule\":" + cleanScheduler().json(cfg, hal::wallclock::now(), p) + "}";
  sendJson(200, j);
}

void handleState() {
  if (webAuthOk()) web->send(200, F("application/json"), climateJson());
}

void handleCapabilities() {
  if (webAuthOk()) sendJson(200, apiCapabilities());
}

void handleCommand() {
  if (!webAuthOk()) return;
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
  std::string answer;
  const int status = apiRunCommand(fields, answer);
  sendJson(status, answer);
}

// The connection is kept: the slot takes a copy of the server's handle and the server's own is emptied, so that it drops
// the request behind the handler. With its handle left it would wait for the close (up to HTTP_MAX_CLOSE_WAIT) on the
// stream's connection, which an online job's first pass then closes (hal/esp8266/http_inl.h, serveBusy). With every
// slot taken the oldest client makes room: a client that vanished without closing would else hold its slot until
// the stall time is over.
void handleEvents() {
  if (!webAuthOk()) return;
  // A restart is pending: a stream would hold memory the update needs.
  if (flashWriteActive()) {
    web->send(503, F("application/json"), F("{\"ok\":false,\"error\":\"an update is running\"}"));
    return;
  }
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
  web->client() = hal::net::TcpClient();
  slot.client.setTimeout(SSE_WRITE_MS);
  hal::net::setNoDelay(slot.client, true);
  hal::net::setSync(slot.client, false);  // a write returns without waiting for the acknowledgement, and lwIP copies the bytes
  slot.used = true;
  slot.opened = ++streamsOpened;
  slot.lastMs = millis();
  // retry is the time in ms an EventSource waits before it reconnects
  // (https://html.spec.whatwg.org/multipage/server-sent-events.html): with more clients than slots each new connection
  // closes the oldest, and this keeps the closed one from coming straight back.
  slot.text = F("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-cache\r\n"
                "Connection: close\r\n\r\nretry: 30000\n\n");
  slot.off = 0;
  pumpStream(slot, slot.lastMs);
}

}  // namespace

const char *apiBuildId() { return BUILD_ID; }

AcProtocol *apiProtocol() { return detectRunning() ? nullptr : protoActive(); }

String climateJson() {
  const AcProtocol *p = apiProtocol();
  // Also while a detection runs: what it dropped stays named.
  const AcProtocol *a = protoActive();
  const KeyMask live = a ? a->failedKeys() : 0;
  const KeyMask failed = failedSettings.carried | live;
  String x;
  if (p) p->extrasJson(x);
  UnitCodes codes{};
  const bool hasCodes = p && p->unitCodes(codes);
  return String(apiClimateJson(p ? p->name() : nullptr, p && p->linkUp(), p ? &p->state() : nullptr, x.c_str(),
                               commandSeq.done, failed, failedSettings.seq,
                               failedSettings.replaced(live, a ? a->replacedKeys() : 0)
                               , hasCodes ? &codes : nullptr
                               ).c_str());
}

namespace {

int runKeyCommand(const std::vector<JsonField> &fields, String &err, String &applied) {
  AcProtocol *p = commandTarget(err);
  if (!p) return finish(409, err);
  if (fields.empty()) {
    err = F("no command");
    return finish(400, err);
  }
  if (p->id() != PROTO_AUX) {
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

}  // namespace

std::string apiCapabilities() {
  const AcProtocol *p = apiProtocol();
  return apiCapabilitiesJson(p, p ? extrasOf(*p) : std::vector<JsonField>());
}

int apiRunCommand(const std::vector<JsonField> &fields, std::string &body) {
  String err, applied;
  int status = 409;
  observeFailures();
  AcProtocol *p = commandTarget(err);
  if (p) {
    p->numbered(0);  // Midea: tells this command's property writes from those already waiting
    status = execute(*p, fields, err, applied);
  }
  noteUserCommand(fields, status == 200 || applied.length());
  finish(status, err);
  const KeyMask keys = apiKeysOf(fields);
  if (status == 200) {
    const uint16_t n = commandSeq.take();
    p->numbered(n);
    failedSettings.named(keys, n, true);
    body = apiQueuedJson(n);
    return status;
  }
  if (applied.length()) failedSettings.named(keys, 0, false);
  body = "{\"error\":\"" + apiEscape(err.c_str()) + "\"";
  if (applied.length()) body += ",\"applied\":\"" + apiEscape(applied.c_str()) + "\"";
  body += "}";
  return status;
}

int apiKeyCommand(const std::vector<JsonField> &fields, String &err) {
  String applied;
  observeFailures();
  const int status = runKeyCommand(fields, err, applied);
  if (status == 200 || applied.length()) failedSettings.named(apiKeysOf(fields), 0, status == 200);
  noteUserCommand(fields, status == 200 || applied.length());
  return status;
}

const char *apiLastError() { return lastError; }

void apiBegin(hal::http::Server &s) {
  web = &s;
  commandSeq.start(hal::rng::next());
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
  observeFailures();
  commandSeq.poll(apiProtocol());  // before the events, so that they carry it
  // An event is put together with operator new, which restarts the dongle when it fails: while an online job runs none
  // is, and a new stream is answered 503 (busyweb.h). An install closes the streams; a check holds the ones it kept
  // (apiMakeRoom).
  if (flashWriteActive() || onlineActive()) {
    apiStop();
    return;
  }
  if (hal::http::TAKES_BUSY_REQUESTS && onlineBusy()) {
    apiHoldStreams();
    return;
  }
  serveStreams();
}

void apiStop() {
  for (EventClient &s : streams)
    if (s.used) dropStream(s, true);
}

void apiMakeRoom() {
  size_t open = 0;
  for (EventClient &s : streams) {
    if (!s.used) continue;
    if (s.client.connected()) open++;
    else dropStream(s, true);
  }
  // One at a time, the oldest first: each look sees the memory the reset before it has given back. The first look's
  // readings are reported with the job, so that the count kept can be explained.
  const size_t before = open;
  uint32_t firstFree = 0, firstBlock = 0;
  while (open) {
    uint32_t free = 0, block = 0;
    const bool fits = hal::tls::streamsFit(open, bridgeClientConnected(), free, block);
    if (open == before) {
      firstFree = free;
      firstBlock = block;
    }
    if (fits) break;
    EventClient *oldest = nullptr;
    for (EventClient &s : streams)
      if (s.used && (!oldest || s.opened < oldest->opened)) oldest = &s;
    dropStream(*oldest, true);
    open--;
  }
  if (before) onlineNoteRoom(firstFree, firstBlock, before, open);
  apiHoldStreams();  // the check may end before apiLoop() has seen it
}
