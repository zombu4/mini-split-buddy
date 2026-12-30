// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// protodetect.cpp - protocol detection (see protodetect.h).
#include "protodetect.h"
#include "acuart.h"
#include "autoname.h"
#include "bridge.h"
#include "config.h"
#include "proto/registry.h"

namespace {

const uint32_t LISTEN_MS = 10000;                 // per module
const uint32_t PROBE_WAIT_MS = 2000;              // for the reply to one probe
const uint8_t PROBE_TRIES = 3;
const uint32_t RETRY_MS = 60000;                  // between sweeps while no protocol is known
const uint32_t SILENCE_MS = 10UL * 60UL * 1000UL;  // no link this long on the running protocol

// Listen order: one line setting after the other. Probe order: the protocols in which the dongle speaks first.
const ProtoId LISTEN_ORDER[] = {PROTO_AUX, PROTO_MIDEA, PROTO_HAIER, PROTO_TCL};
const ProtoId PROBE_ORDER[] = {PROTO_MIDEA, PROTO_HAIER, PROTO_TCL};
const size_t LISTEN_N = sizeof(LISTEN_ORDER) / sizeof(LISTEN_ORDER[0]);
const size_t PROBE_N = sizeof(PROBE_ORDER) / sizeof(PROBE_ORDER[0]);

enum State : uint8_t { D_IDLE, D_LISTENING, D_PROBING, D_WAITING };
// How the last sweep that found nothing ran: not at all (or old news), unhindered, with a TCP bridge client connected
// when its listening ended (nothing was sent), or with its probes cut off by such a client.
enum Nothing : uint8_t { N_NONE, N_SEARCHED, N_HELD, N_CUT };
State state = D_IDLE;
bool probes = false;       // the running sweep sends probes also with a saved protocol (the user asked)
bool probesOwed = false;   // a TCP bridge client kept probes from going out; still searching
size_t idx = 0;            // position in LISTEN or PROBE
uint8_t tries = 0;         // probes sent to the present candidate
uint32_t since = 0;        // start of the present window
ProtoId result = PROTO_NONE;
Nothing nothing = N_NONE;
ProtoId watched = PROTO_NONE;   // the module whose silence is being timed
uint32_t aliveMs = 0;           // when it last had a link, or was first seen
uint32_t probeBytes = 0;

// Run the module of id; false if there is none or its UART cannot be opened. Listen-only is set first, so that
// nothing can go out between begin() and the first loop().
bool activate(ProtoId id, bool listenOnly) {
  if (!protoRegistered(id)) return false;
  protoActivate(id, listenOnly);
  return protoActive() != nullptr;
}

// Valid frames within one window that make a match. AUX and TCL frames carry a check over a fixed header; a Midea or
// Haier frame has no start of that strength (Haier without CRC is an 8-bit sum), so line noise could pass once.
uint32_t framesNeeded(ProtoId id) { return id == PROTO_MIDEA || id == PROTO_HAIER ? 2 : 1; }

bool savedProtocol() { return cfg.proto_detected == 1 && protoRegistered(static_cast<ProtoId>(cfg.protocol)); }

void found(ProtoId id) {
  state = D_IDLE;
  result = id;
  probesOwed = false;
  watched = PROTO_NONE;
  protoSetListenOnly(false);
  protoActivate(id);  // starts the module over, now allowed to transmit
  bool changed = cfg.protocol != id || cfg.proto_detected != 1;
  cfg.protocol = id;
  cfg.proto_detected = 1;
  if (autoNameApply(cfg)) changed = true;  // the host name follows the protocol (autoname.h)
  if (changed) configSaveOwn();
}

// The sweep is over without a match; how says what it could do (N_SEARCHED, N_HELD or N_CUT).
void failed(Nothing how) {
  nothing = how;
  if (savedProtocol()) {
    // The saved protocol runs again: a unit in which the dongle speaks first is only heard when it is asked. It takes
    // over a bridge pause (registry.cpp). Probes a bridge client held back are not sent later.
    state = D_IDLE;
    probesOwed = false;
    watched = PROTO_NONE;
    protoSetListenOnly(false);
    since = millis();
    protoActivate(static_cast<ProtoId>(cfg.protocol));
    return;
  }
  // Nothing is known: go on listening on the first line setting until the next sweep.
  state = D_WAITING;
  idx = 0;
  since = millis();
  activate(LISTEN_ORDER[0], true);
}

void sendProbe() {
  uint8_t f[64];  // the longest probe is the 34 byte Midea query
  AcProtocol *p = protoActive();
  // Nothing goes out while a TCP bridge client owns the line or without a TX pin; the window runs on.
  if (p && !bridgeEnginePaused() && acUartCanSend()) {
    size_t n = p->probe(f, sizeof(f));
    probeBytes += acUartWrite(f, n);
    p->probeSent(f, n);
  }
  tries++;
  since = millis();
}

// Start the probe window of PROBE_ORDER[idx] or of the next one that can be opened.
void probeFrom(size_t i) {
  for (idx = i; idx < PROBE_N; idx++) {
    if (!activate(PROBE_ORDER[idx], true)) continue;
    state = D_PROBING;
    tries = 0;
    sendProbe();
    return;
  }
  failed(N_SEARCHED);
}

// Start the listen window of LISTEN_ORDER[idx] or of the next one that can be opened.
void listenFrom(size_t i) {
  for (idx = i; idx < LISTEN_N; idx++) {
    if (!activate(LISTEN_ORDER[idx], true)) continue;
    state = D_LISTENING;
    since = millis();
    return;
  }
  // A receive-only wiring can ask nothing, and nothing is asked while a TCP bridge client owns the line: the sweep
  // ends after listening.
  const bool held = bridgeEnginePaused();
  // With no saved protocol every sweep asks; a saved one is only listened for, unless the user asked.
  if ((probes || !savedProtocol()) && acUartCanSend()) {
    if (!held) {
      probeFrom(0);
      return;
    }
    probesOwed = true;
  }
  failed(held ? N_HELD : N_SEARCHED);
}

}  // namespace

void detectStart(bool allowProbes) {
  probes = allowProbes;
  probesOwed = false;
  result = PROTO_NONE;
  nothing = N_NONE;
  listenFrom(0);
}

void detectStop() {
  if (state != D_IDLE) protoSetListenOnly(false);
  state = D_IDLE;
  probesOwed = false;
  nothing = N_NONE;
  watched = PROTO_NONE;
}

void detectLoop() {
  uint32_t now = millis();
  AcProtocol *p = protoActive();
  if (state == D_IDLE) {
    if (!p) {
      // The saved protocol's module could not be allocated (registry.cpp, protoError): it is tried again.
      if (protoError() && savedProtocol() && now - since >= RETRY_MS) {
        since = now;
        protoActivate(static_cast<ProtoId>(cfg.protocol));
      }
      return;
    }
    if (p->id() != watched) {
      watched = p->id();
      aliveMs = now;
    }
    if (p->linkUp()) {
      aliveMs = now;
      nothing = N_NONE;  // the unit answers again: the failed sweep is no longer news
    } else if (bridgeEnginePaused()) {
      aliveMs = now;  // the module is told to be silent and a sweep would change the client's line settings
    } else if (now - aliveMs >= SILENCE_MS) {
      detectStart(false);
    }
    return;
  }
  ProtoId candidate = state == D_PROBING ? PROBE_ORDER[idx] : LISTEN_ORDER[idx];
  if (p && p->id() == candidate && p->matchCount() >= framesNeeded(candidate)) {
    found(candidate);
    return;
  }
  // A TCP bridge client that has the module paused owns the line: probing stops, listening goes on.
  if (state == D_PROBING && bridgeEnginePaused()) {
    probesOwed = true;
    failed(N_CUT);
    return;
  }
  // The client is gone and the search still runs: a new sweep sends the probes it held back.
  if (probesOwed && !bridgeEnginePaused()) {
    detectStart(true);
    return;
  }
  switch (state) {
    case D_LISTENING:
      if (now - since >= LISTEN_MS) listenFrom(idx + 1);
      break;
    case D_PROBING:
      if (now - since < PROBE_WAIT_MS) break;
      if (tries < PROBE_TRIES) sendProbe();
      else probeFrom(idx + 1);
      break;
    case D_WAITING:
      if (now - since >= RETRY_MS) listenFrom(0);
      break;
    default:
      break;
  }
}

bool detectRunning() { return state != D_IDLE; }

ProtoId detectResult() { return result; }

uint32_t detectProbeBytes() { return probeBytes; }

String detectStatus() {
  static const char LISTEN_ONLY[] = "listening only — TCP bridge connected, no probes sent";
  char buf[128];
  AcProtocol *p = protoActive();
  const char *name = p ? p->name() : "none";
  // What to say about the last sweep that found nothing.
  const char *missed = nothing == N_HELD  ? "nothing heard while a TCP bridge client was connected (no probes sent)"
                       : nothing == N_CUT ? "nothing heard; a TCP bridge client stopped the probes"
                                          : "nothing detected";
  switch (state) {
    case D_LISTENING:
      if (bridgeEnginePaused()) snprintf(buf, sizeof(buf), "%s", LISTEN_ONLY);
      else snprintf(buf, sizeof(buf), "listening for %s", name);
      break;
    case D_PROBING:
      snprintf(buf, sizeof(buf), "probing %s (%u of %u)", name, static_cast<unsigned>(tries),
               static_cast<unsigned>(PROBE_TRIES));
      break;
    case D_WAITING:
      // A client that came after an unhindered sweep: the dongle only listens now.
      if (nothing == N_SEARCHED && bridgeEnginePaused()) snprintf(buf, sizeof(buf), "%s", LISTEN_ONLY);
      else snprintf(buf, sizeof(buf), "%s; listening, next sweep within 60 s", missed);
      break;
    default:
      if (!p && protoError())
        snprintf(buf, sizeof(buf), "%s", protoError());
      else if (result != PROTO_NONE && protoRegistered(result))
        snprintf(buf, sizeof(buf), "detected %s", protoName(result));
      else if (nothing != N_NONE)
        snprintf(buf, sizeof(buf), "%s; using the saved %s", missed, name);
      else
        snprintf(buf, sizeof(buf), "using %s", name);
      break;
  }
  return String(buf);
}
