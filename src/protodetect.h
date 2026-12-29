// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// protodetect.h - find the protocol the indoor unit speaks, on the configured UART wiring.
//
// A sweep opens one protocol module after the other in listen-only mode (nothing is transmitted), 10 s each:
// AUX (4800 8E1), Midea and Haier (both 9600 8N1), TCL (9600 8E1). The match is the first module that receives one
// valid AUX or TCL frame, two valid Midea frames of appliance type 0xAC, or two valid Haier frames, within its
// window. Then the read-only status query of Midea, Haier and TCL is sent, 3 times each, waiting 2 s for a reply; the
// same counts apply to the replies. No set frame is ever sent. With a saved protocol only a sweep the user asked for
// sends these queries; with none saved every sweep does.
// A match is saved in cfg.protocol with cfg.proto_detected = 1 and its module runs normally. Without a match a saved
// protocol runs again; without a saved one the dongle goes on listening and starts the sweep again 60 s after it ends.
// While no sweep runs, 10 minutes without a link on the running protocol start a sweep that only listens if that
// protocol is the saved one; the time does not run while a TCP bridge client has the module paused.
// While a client has the module paused, no probe is sent. Listening goes on as above, line settings included, so a unit
// that transmits by itself is still matched and saved; the status says "listening only". A client that connects while
// probes are going out stops them, which ends that sweep. If no protocol is saved and the search still runs when the
// client is gone, a new sweep with probes starts where the client held back probes.
#pragma once
#include <Arduino.h>
#include "proto/protocol.h"

void detectStart(bool askSaved);     // start a sweep; askSaved: the user asked, so probe with a saved protocol too
void detectStop();                   // drop a running sweep and restart the silence time
void detectLoop();                   // call on every loop() pass, after the running module's loop()
bool detectRunning();                // a sweep is running or waiting to be repeated
String detectStatus();               // one line for the status page
ProtoId detectResult();              // what the last sweep found; PROTO_NONE while it runs or if it found nothing
uint32_t detectProbeBytes();         // probe bytes sent since start (drives the activity LED)
