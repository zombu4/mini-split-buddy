// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host stand-in for FreeRTOS software timers: the one timer a test creates, to be run by the test.
#pragma once
#include <FreeRTOS.h>
typedef void *TimerHandle_t;
struct FakeTimer {
  void (*callback)(TimerHandle_t) = nullptr;
  TickType_t period = 0;
  bool repeats = false, started = false;
  bool createFails = false, startFails = false;
};
inline FakeTimer fakeTimer;
inline TimerHandle_t xTimerCreate(const char *, TickType_t period, long repeats, void *, void (*callback)(TimerHandle_t)) {
  if (fakeTimer.createFails) return nullptr;
  fakeTimer.callback = callback;
  fakeTimer.period = period;
  fakeTimer.repeats = repeats != 0;
  return &fakeTimer;
}
inline BaseType_t xTimerStart(TimerHandle_t, TickType_t) {
  if (fakeTimer.startFails) return 0;
  fakeTimer.started = true;
  return pdPASS;
}
