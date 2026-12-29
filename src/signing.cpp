// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// signing.cpp - see signing.h.
#ifdef MSB_ONLINE_UPDATE
#include <Arduino.h>
#include "signing.h"
#include "jsonout.h"
#include "onlineprefs.h"
#include "web.h"
#include "hal/ota_policy.h"
#include "hal/sys.h"
#include "hal/wallclock.h"

namespace {
const uint32_t WINDOW_MS = 600000;
const int64_t WINDOW_S = 600, SKEW_S = 60;  // SKEW_S: how far the clock may step back over the power cycle
const time_t CLOCK_SET = 1600000000;        // a later clock has been set by NTP (cleansched.h)
const uint32_t RETRY_MS = 1000;

bool requestedHere = false;  // step 1 was taken in this run: waiting for the power cycle
uint32_t requestedMs = 0;
bool confirmable = false;    // this run started by power-on with a request in flash: waiting for the confirmation
uint32_t requestedAt = 0;    // time of day of that request, 0: the clock was not set then
uint32_t triedMs = 0;
bool stale = false;          // a request that no longer counts is still in flash

uint32_t timeOfDay() {
  const time_t now = hal::wallclock::now();
  return now > CLOCK_SET ? static_cast<uint32_t>(now) : 0;
}

// Takes a request out of flash, also while the RTL8720CF image is on trial: this only takes a permission away.
bool dropRequest() {
  OnlinePrefs p = onlinePrefsLoad();
  if (!p.offPending) return true;
  p.offPending = false;
  p.offRequestedAt = 0;
  return onlinePrefsSave(p, true);
}

// 1: the power-on came in time after the request, -1: too late, 0: not known until the clock is set.
int inTime() {
  if (!requestedAt) return 1;  // no time of day to compare with: the request's expiry while running bounds it
  const uint32_t now = timeOfDay();
  if (!now) return 0;
  const int64_t between = static_cast<int64_t>(now) - millis() / 1000 - requestedAt;
  return between <= WINDOW_S && between >= -SKEW_S ? 1 : -1;
}

void expire() {
  if (requestedHere && millis() - requestedMs >= WINDOW_MS) {
    requestedHere = false;
    stale = true;
  }
  if (confirmable && (millis() >= WINDOW_MS || inTime() < 0)) confirmable = false;
}

// Whole seconds left of a window that began at from.
uint32_t secondsLeft(uint32_t from) {
  const uint32_t gone = millis() - from;
  return gone >= WINDOW_MS ? 0 : (WINDOW_MS - gone + 999) / 1000;
}
}

bool signingRequired() { return !onlinePrefsLoad().unsignedAllowed; }

void signingBegin() {
  signingForget();
  const OnlinePrefs p = onlinePrefsLoad();
  if (!p.offPending) return;
  // It counts only if it is gone from flash: it must not count a second time.
  if (!dropRequest()) {
    stale = true;
    return;
  }
  if (!hal::sys::powerOn() || p.unsignedAllowed) return;
  confirmable = true;
  requestedAt = p.offRequestedAt;
}

void signingLoop() {
  expire();
  if (stale && millis() - triedMs >= RETRY_MS) {
    triedMs = millis();
    stale = !dropRequest();
  }
}

void signingForget() { requestedHere = confirmable = stale = false; }

int signingRequestOff(const char *&why) {
  why = nullptr;
  expire();
  if (flashWriteActive()) why = "busy with an update";
  else if (!signingRequired()) why = "signature checking is off already";
  else if (hal::ota_policy::settingsLocked()) why = "the new firmware is on trial: settings are locked";
  else if (confirmable) why = "a request waits for its confirmation";
  if (why) return 409;
  // One that is already pending stays as it is: asking again writes no flash and does not start its window again.
  if (requestedHere) return 200;
  OnlinePrefs p = onlinePrefsLoad();
  p.offPending = true;
  p.offRequestedAt = timeOfDay();
  if (!onlinePrefsSave(p)) {
    why = "flash write failed";
    return 409;
  }
  stale = false;
  requestedHere = true;
  requestedMs = millis();
  return 200;
}

int signingConfirmOff(const char *&why) {
  why = nullptr;
  expire();
  if (flashWriteActive()) why = "busy with an update";
  else if (hal::ota_policy::settingsLocked()) why = "the new firmware is on trial: settings are locked";
  else if (!confirmable)
    why = requestedHere ? "pull the dongle's plug and put it back first"
                        : "nothing to confirm: ask for it again, then pull the plug within 10 minutes";
  else if (!inTime()) why = "the clock is not set yet: try again in a moment";
  if (why) return 409;
  OnlinePrefs p = onlinePrefsLoad();
  p.unsignedAllowed = true;
  p.offPending = false;
  p.offRequestedAt = 0;
  if (!onlinePrefsSave(p)) {
    why = "flash write failed";
    return 409;
  }
  confirmable = false;
  return 200;
}

int signingRequireOn(const char *&why) {
  why = nullptr;
  if (flashWriteActive()) {
    why = "busy with an update";
    return 409;
  }
  signingForget();
  OnlinePrefs p = onlinePrefsLoad();
  if (!p.unsignedAllowed && !p.offPending) return 200;
  p.unsignedAllowed = p.offPending = false;
  p.offRequestedAt = 0;
  // Also on trial: switching the check on again is always possible.
  if (!onlinePrefsSave(p, true)) {
    why = "flash write failed";
    return 409;
  }
  return 200;
}

namespace {
// The "signature" member of /api/v1/info, without an allocation of its own.
template <class Out> void writeInfo(Out &j) {
  expire();
  j.add(",\"signature\":{\"required\":");
  j.add(signingRequired() ? "true" : "false");
  j.add(",\"off_step\":");
  j.add(requestedHere ? "\"power_cycle\"" : confirmable ? "\"confirm\"" : "null");
  j.add(",\"seconds_left\":");
  if (requestedHere) jsonNumber(j, secondsLeft(requestedMs));
  else if (confirmable) jsonNumber(j, secondsLeft(0));
  else j.add("null");
  j.add("}");
}
}

void signingAppendInfo(std::string &j) {
  StringOut out{j};
  writeInfo(out);
}

void signingStatusInfo(FixedOut &j) { writeInfo(j); }
#endif
