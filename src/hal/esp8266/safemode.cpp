// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// safemode.cpp - crash-loop counter in RTC user memory (survives resets, lost on power loss).
#include "../../safemode.h"
#include <user_interface.h>

static const uint32_t RTC_OFFSET = 96;       // in 4-byte blocks; eboot's command uses blocks 0..31
static const uint32_t RTC_MAGIC = 0x5AFE0DE1;
static const uint32_t CLEAR_AFTER_MS = 60000;
static const uint32_t RTC_CRASH_FLAG_OFFSET = 100;  // block written by the postmortem crash callback
static const uint32_t CRASH_FLAG = 0xC7A5C7A5;

// Called by the core on every postmortem path (exceptions, abort, panic, failed new, stack smashing:
// core_esp8266_postmortem.cpp line 276), including those that restart with a soft-restart reason.
extern "C" void diag_crash_hook(uint32_t reason);  // diag.cpp

extern "C" void custom_crash_callback(struct rst_info *ri, uint32_t, uint32_t) {
  safeModeMarkCrash();
  diag_crash_hook(ri ? ri->reason : 0);
}

void safeModeMarkCrash() {
  uint32_t f = CRASH_FLAG;
  ESP.rtcUserMemoryWrite(RTC_CRASH_FLAG_OFFSET, &f, sizeof(f));
}

struct RtcRecord {
  uint32_t magic;
  uint32_t crashes;
  uint32_t force_safe;  // 1 = enter safe mode on the next boot
  uint32_t check;       // magic ^ crashes ^ force_safe ^ 0xFFFFFFFF
};

static RtcRecord rec;
static bool cleared = false;

static void writeRec() {
  rec.magic = RTC_MAGIC;
  rec.check = rec.magic ^ rec.crashes ^ rec.force_safe ^ 0xFFFFFFFF;
  ESP.rtcUserMemoryWrite(RTC_OFFSET, reinterpret_cast<uint32_t *>(&rec), sizeof(rec));
}

BootMode safeModeBegin() {
  ESP.rtcUserMemoryRead(RTC_OFFSET, reinterpret_cast<uint32_t *>(&rec), sizeof(rec));
  if (rec.magic != RTC_MAGIC || rec.check != (rec.magic ^ rec.crashes ^ rec.force_safe ^ 0xFFFFFFFF)) {
    rec.crashes = 0;
    rec.force_safe = 0;
  }
  uint32_t flag = 0;
  ESP.rtcUserMemoryRead(RTC_CRASH_FLAG_OFFSET, &flag, sizeof(flag));
  uint32_t zero = 0;
  ESP.rtcUserMemoryWrite(RTC_CRASH_FLAG_OFFSET, &zero, sizeof(zero));
  uint32_t reason = ESP.getResetInfoPtr()->reason;
  if (flag == CRASH_FLAG || reason == REASON_WDT_RST || reason == REASON_EXCEPTION_RST ||
      reason == REASON_SOFT_WDT_RST) {
    rec.crashes++;
  } else if (reason == REASON_SOFT_RESTART) {
    // a deliberate restart (web UI, OTA): leave the count as it is
  } else {
    rec.crashes = 0;  // power-on, external reset, deep-sleep wake: not a crash
  }
  bool forced = rec.force_safe != 0;
  rec.force_safe = 0;
  writeRec();

  if (rec.crashes >= 6) return BOOT_SAFE_DEFAULTS;
  if (rec.crashes >= 3 || forced) return BOOT_SAFE;
  return BOOT_NORMAL;
}

void safeModeLoop() {
  if (!cleared && millis() > CLEAR_AFTER_MS) {
    cleared = true;
    if (rec.crashes != 0) {
      rec.crashes = 0;
      writeRec();
    }
  }
}

void safeModeForceNext() {
  rec.force_safe = 1;
  writeRec();
}

uint32_t safeModeCrashCount() { return rec.crashes; }

const char *resetReasonText() {
  switch (ESP.getResetInfoPtr()->reason) {
    case REASON_DEFAULT_RST: return "power on";
    case REASON_WDT_RST: return "hardware watchdog";
    case REASON_EXCEPTION_RST: return "exception";
    case REASON_SOFT_WDT_RST: return "software watchdog";
    case REASON_SOFT_RESTART: return "software restart";
    case REASON_DEEP_SLEEP_AWAKE: return "deep sleep wake";
    case REASON_EXT_SYS_RST: return "external reset";
    default: return "unknown";
  }
}
