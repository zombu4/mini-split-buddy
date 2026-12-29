// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// diag.cpp - AmebaZ2 side of ../../diag.h: the watchdog. No record of the previous run is kept: it is written too
// often for flash, and RAM that keeps its content over a reset has not been shown on this chip.
//
// The hardware watchdog (LibreTiny lt_wdt_enable / lt_wdt_feed, cores/realtek-amb/base/api/lt_wdt.c) resets the chip
// HARDWARE_MS after the last feed. A FreeRTOS timer feeds it once a second while loop() has completed a pass (or a
// long operation called diagFeed()) within STALL_MS, or while a flash write has paused the check. Stuck code therefore
// ends in a watchdog reset after at most STALL_MS + HARDWARE_MS; code that stops the scheduler, after HARDWARE_MS.
#include <Arduino.h>
#include <libretiny.h>
#include <FreeRTOS.h>
#include <timers.h>
#include "../../diag.h"

static const uint32_t HARDWARE_MS = 20000;
static const uint32_t STALL_MS = 120000;  // the loop-stall limit of the ESP8266 build
static const uint32_t CHECK_MS = 1000;

static volatile uint32_t lastProgressMs = 0;
static volatile bool paused = false;
static uint32_t disconnects = 0;

static void check(TimerHandle_t) {
  if (paused || millis() - lastProgressMs < STALL_MS) lt_wdt_feed();
}

void diagBegin() {
  lastProgressMs = millis();
  TimerHandle_t timer = xTimerCreate("wdt", pdMS_TO_TICKS(CHECK_MS), pdTRUE, nullptr, check);
  // Without the timer nothing would feed the watchdog during a long call, so it is then left off.
  if (timer && xTimerStart(timer, 0) == pdPASS) lt_wdt_enable(HARDWARE_MS);
}

void diagFeed() { lastProgressMs = millis(); }
// The loop task runs at osPriorityRealtime and only yields between passes (cores/common/arduino/src/main.c), which lets
// no task of lower priority run. It therefore sleeps one tick at the end of each pass.
void diagLoop() {
  diagFeed();
  delay(1);
}
void diagPause(bool p) {
  paused = p;
  diagFeed();
}
void diagSetPhase(DiagPhase) {}
void diagNoteHttp() {}
void diagNoteDisconnect(uint8_t) { disconnects++; }
void diagSetNet(uint8_t, bool) {}
void diagRecordCause(DiagCause) {}
uint32_t diagDisconnects() { return disconnects; }

String diagPrevJson() { return String("{\"valid\":false,\"disconnects_now\":") + String(disconnects) + "}"; }
String diagPrevText() { return F("no record: this build keeps none"); }
