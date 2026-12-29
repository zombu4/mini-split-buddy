// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ESP8266 side of ../retain.h.
#pragma once
#include <Arduino.h>

// The self clean record lives in the last four blocks of RTC user memory (safemode.cpp uses 96..100, diag.cpp
// 104..123). It survives reboots, so a night is not used twice. A power loss clears it; the date of the last sent
// start is therefore also in the settings (clean_sent_day), written once for each start. The settings also hold since
// when the schedule is in force (clean_armed_since), written when it is first used and after each change of it.
namespace hal::retain {
static const uint32_t RTC_CLEAN_OFFSET = 124;

// A run under way (a unit that was on is being cleaned) lives in blocks 32..43, above eboot's command in 0..31.
static const uint32_t RTC_RUN_OFFSET = 32;

HAL_INLINE bool readCleanRecord(CleanRecord &r) {
  return ESP.rtcUserMemoryRead(RTC_CLEAN_OFFSET, reinterpret_cast<uint32_t *>(&r), sizeof(r));
}
HAL_INLINE bool readCleanRun(CleanRun &r) {
  return ESP.rtcUserMemoryRead(RTC_RUN_OFFSET, reinterpret_cast<uint32_t *>(&r), sizeof(r));
}
HAL_INLINE void writeCleanRecord(CleanRecord &r) {
  ESP.rtcUserMemoryWrite(RTC_CLEAN_OFFSET, reinterpret_cast<uint32_t *>(&r), sizeof(r));
}
HAL_INLINE void writeCleanRun(CleanRun &r) {
  ESP.rtcUserMemoryWrite(RTC_RUN_OFFSET, reinterpret_cast<uint32_t *>(&r), sizeof(r));
}
}
