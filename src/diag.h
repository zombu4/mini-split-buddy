// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// diag.h - run record that survives resets (RTC user memory) and the loop-stall watchdog.
//
// A record in RTC user memory, blocks 104..123 (safemode.cpp uses 96..100, eboot 0..31), is refreshed every
// 10 s from loop() with uptime, heap minima, WiFi state and the module loop() was in. A crash, the network
// watchdog (netmgr.cpp) and the loop-stall watchdog write their cause into it before the restart. At boot the
// record of the previous run is copied to RAM (diagPrevJson) and a new record starts. RTC memory is lost on power
// loss, so after a power-on there is no previous run.
//
// Loop-stall watchdog: an os_timer checks every 5 s that loop() has completed a pass (or that a long operation
// called diagFeed()) within LOOP_STALL_MS. It catches code that is stuck but keeps yielding, which the core's
// software watchdog does not see; code stuck without yielding is reset by the software watchdog
// (core_esp8266_postmortem.cpp) and counted by safemode.cpp.
#pragma once
#include <Arduino.h>

enum DiagPhase : uint8_t {
  PH_SETUP = 0, PH_OTA, PH_WEB, PH_NET, PH_SAFE, PH_AUX, PH_DETECT, PH_BRIDGE, PH_MQTT, PH_BUTTON, PH_LED,
  PH_REBOOT, PH_IDLE
};
enum DiagCause : uint8_t { CAUSE_NONE = 0, CAUSE_NET_WATCHDOG = 1, CAUSE_LOOP_STALL = 2, CAUSE_CRASH = 3,
                           CAUSE_REBOOT = 4 };

void diagBegin();                    // first in setup(), after safeModeBegin(): saves the previous record
void diagLoop();                     // end of every loop() pass: feeds the stall watchdog, heartbeat every 10 s
void diagSetPhase(DiagPhase p);      // before each module call in loop()
void diagFeed();                     // from long operations inside one loop() pass
void diagHeapSample();               // ESP8266: the heap minima now, for an upload (loop() does not run meanwhile)
void diagPause(bool paused);         // stall watchdog off while a flash write runs
void diagNoteHttp();                 // an HTTP request arrived
void diagNoteDisconnect(uint8_t reason);
void diagSetNet(uint8_t phase, bool apOn);
void diagRecordCause(DiagCause c);   // written to RTC at once (used just before a deliberate restart)
String diagPrevJson();               // the previous run, as a JSON object
String diagPrevText();               // one line for the status page
uint32_t diagDisconnects();
