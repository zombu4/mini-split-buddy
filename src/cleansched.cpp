// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// cleansched.cpp - see cleansched.h.
#include "cleansched.h"
#include "tzrule.h"
#include <cstdio>
#include <cstdlib>

namespace {

const uint32_t RECORD_MAGIC = 0xC1EA4E01;
const uint32_t RUN_MAGIC = 0xC1EA4E11;
// CleanRun::flags
const uint8_t RUN_F_NIGHT_OPEN = 0x01;   // the night of the run is not decided yet
const uint8_t RUN_F_SEEN_OFF = 0x02;     // a status since the start said off
const uint8_t RUN_F_CANCEL = 0x04;       // a user command: nothing is restored
const uint8_t RUN_F_POWERED_OFF = 0x08;  // the scheduler sent power off
const int64_t DAY_S = 86400;

// The longest offset a time zone rule may have (tzrule.h).
const int64_t MAX_OFFSET_S = 14 * 3600;

// Days from 1970-01-01 to a date of the Gregorian calendar (the C library here has no timegm()).
int64_t daysFromCivil(int year, int month, int day) {
  year -= month <= 2;
  const int era = year / 400;
  const int yoe = year - era * 400;
  const int doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
  const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097LL + doe - 719468;
}

// Local time as seconds since 1970-01-01 00:00 local, by the TZ setting.
int64_t localSeconds(time_t utc) {
  struct tm t;
  localtime_r(&utc, &t);
  return daysFromCivil(t.tm_year + 1900, t.tm_mon + 1, t.tm_mday) * DAY_S + t.tm_hour * 3600 + t.tm_min * 60 +
         t.tm_sec;
}

// The first UTC second whose local time is at or after local.
time_t utcOfLocal(int64_t local) {
  // The offsets in force before and after. The search assumes at most one change of the clock between the two probes;
  // tzRuleValid() also takes rules with two changes less than 28 h apart, and for those the instant found can be off
  // (the search still ends).
  const time_t before = static_cast<time_t>(local - MAX_OFFSET_S), after = static_cast<time_t>(local + MAX_OFFSET_S);
  const time_t a = static_cast<time_t>(local - (localSeconds(before) - before));
  const time_t b = static_cast<time_t>(local - (localSeconds(after) - after));
  time_t lo = a < b ? a : b, hi = a < b ? b : a;
  if (localSeconds(lo) == local) return lo;  // the only, or the first of two
  if (localSeconds(hi) == local) return hi;
  // The clock skips this time: the answer is the moment it jumps, between the two candidates.
  while (hi - lo > 1) {
    const time_t mid = lo + (hi - lo) / 2;
    if (localSeconds(mid) < local) lo = mid;
    else hi = mid;
  }
  return hi;
}

int64_t slotOfDay(const Config &c) { return c.clean_hour * 3600 + c.clean_minute * 60; }

// The UTC time of the slot of a local day.
time_t slotInstant(const Config &c, int64_t night) { return utcOfLocal(night * DAY_S + slotOfDay(c)); }

// The latest night whose slot time has come. It starts a day ahead: a clock set back over midnight shows the previous
// date again, and a slot pushed past midnight by a gap belongs to the day before.
int32_t latestNight(const Config &c, time_t utc) {
  int32_t night = static_cast<int32_t>(localSeconds(utc) / DAY_S) + 1;
  while (slotInstant(c, night) > utc) night--;
  return night;
}

// The slot day of the week that night belongs to. Day 0, 1970-01-01, was a Thursday (weekday 4, 0 = Sunday).
int32_t cycleOf(int32_t night, uint8_t weekday) { return night - ((night + 4) % 7 + 7 - weekday) % 7; }

// True if the schedule was in force at the slot time of the week that begins with cycle.
bool inForce(const Config &c, int32_t cycle, uint32_t armedSince) {
  return static_cast<int64_t>(slotInstant(c, cycle)) >= static_cast<int64_t>(armedSince);
}

std::string formatTime(const struct tm &parts) {
  char b[24];
  timeText(parts, b);
  return b;
}

// The date of a local day number (days since 1970-01-01).
std::string formatDay(int32_t day) {
  const time_t t = static_cast<time_t>(day * DAY_S);
  struct tm parts;
  gmtime_r(&t, &parts);  // the number already counts local days: no offset is applied again
  return formatTime(parts).substr(0, 10);
}

bool supported(const AcProtocol *p) { return p && (p->caps() & CAP_SELF_CLEAN); }

// What became of the frame, as the result of the night.
CleanResult resultOf(CleanSend o) {
  switch (o) {
    case CSEND_SENT: return CLEAN_SENT;
    case CSEND_RUNNING: return CLEAN_RUNNING;
    case CSEND_SILENCED: return CLEAN_BUSY;
    case CSEND_NO_REPLY: return CLEAN_NO_REPLY;
    case CSEND_REPLACED: return CLEAN_REPLACED;
    case CSEND_REFUSED: return CLEAN_REFUSED;
    default: return CLEAN_NO_LINK;  // CSEND_NO_LINK, or CSEND_NONE after the module started again
  }
}

// The names below are kept in flash, which the ESP8266 cannot read byte by byte (pgmspace.h).
std::string fromFlash(PGM_P p) {
  std::string s(strlen_P(p), '\0');
  memcpy_P(&s[0], p, s.size());
  return s;
}

CleanScheduler instance;

}  // namespace

CleanScheduler &cleanScheduler() { return instance; }

void cleanRecordSeal(CleanRecord &r) {
  r.magic = RECORD_MAGIC;
  r.check = configCrcBytes(reinterpret_cast<const uint8_t *>(&r), offsetof(CleanRecord, check));
}

bool cleanRecordValid(const CleanRecord &r) {
  return r.magic == RECORD_MAGIC &&
         r.check == configCrcBytes(reinterpret_cast<const uint8_t *>(&r), offsetof(CleanRecord, check));
}

void cleanRunSeal(CleanRun &r) {
  r.magic = RUN_MAGIC;
  r.check = configCrcBytes(reinterpret_cast<const uint8_t *>(&r), offsetof(CleanRun, check));
}

bool cleanRunValid(const CleanRun &r) {
  return r.magic == RUN_MAGIC && r.phase > RUN_IDLE && r.phase <= RUN_RESTORE &&
         r.check == configCrcBytes(reinterpret_cast<const uint8_t *>(&r), offsetof(CleanRun, check));
}

const char *cleanRestoreName(uint8_t restore) {
  switch (restore) {
    case RESTORE_PENDING: return PSTR("pending");
    case RESTORE_DONE: return PSTR("restored");
    case RESTORE_CANCELLED: return PSTR("cancelled by user");
    case RESTORE_INTERRUPTED: return PSTR("interrupted");
    case RESTORE_FAILED: return PSTR("failed");
    case RESTORE_RESTART: return PSTR("not restored: restart");
    case RESTORE_TIMED_OUT: return PSTR("timed out");
    default: return PSTR("none");
  }
}

const char *cleanResultName(uint8_t result) {
  switch (result) {
    case CLEAN_SENT: return PSTR("start sent");
    case CLEAN_RUNNING: return PSTR("skipped: unit running");
    case CLEAN_NO_LINK: return PSTR("skipped: no link");
    case CLEAN_BUSY: return PSTR("skipped: busy");
    case CLEAN_REFUSED: return PSTR("skipped: refused");
    case CLEAN_NO_REPLY: return PSTR("skipped: no reply");
    case CLEAN_REPLACED: return PSTR("skipped: replaced by a command");
    case CLEAN_MISSED: return PSTR("skipped: missed (no time / no unit)");
    default: return PSTR("none");
  }
}

void CleanScheduler::restore(const CleanRecord &r) {
  if (cleanRecordValid(r)) rec_ = r;
}

// A start was sent in the week that begins with cycle, by the record or by the stored date.
bool CleanScheduler::doneInWeek(const Config &c, int32_t cycle) const {
  const int32_t stored = c.clean_sent_day;
  return rec_.ok_day >= cycle || (stored >= cycle && stored < cycle + 7);
}

// A week that counts and is not yet cleaned, and either the slot night itself or a retry after a skip in this week.
bool CleanScheduler::eligible(const Config &c, int32_t night, uint32_t armedSince) const {
  const int32_t cycle = cycleOf(night, c.clean_weekday);
  if (night == rec_.last_day || doneInWeek(c, cycle) || !inForce(c, cycle, armedSince)) return false;
  return night == cycle || rec_.retry_cycle == cycle;
}

void CleanScheduler::lastDecision(const Config &c, int32_t &day, uint8_t &result) const {
  day = rec_.last_day;
  result = rec_.result;
  // After a power loss the record is empty or older; the stored date still tells of the start.
  if (c.clean_sent_day > rec_.last_day) {
    day = c.clean_sent_day;
    result = CLEAN_SENT;
  }
}

// The restore outcome belongs to the record's night only.
uint8_t CleanScheduler::restoreOf(int32_t day) const {
  return day == rec_.last_day ? rec_.restore : static_cast<uint8_t>(RESTORE_NONE);
}

void CleanScheduler::decide(int32_t night, uint8_t weekday, CleanResult why) {
  rec_.last_day = static_cast<uint16_t>(night);
  rec_.result = why;
  if (why == CLEAN_SENT) rec_.ok_day = static_cast<uint16_t>(night);
  else rec_.retry_cycle = static_cast<uint16_t>(cycleOf(night, weekday));
  rec_.restore = run_.phase != RUN_IDLE ? RESTORE_PENDING : RESTORE_NONE;
  cleanRecordSeal(rec_);
  waitNight_ = 0;
  sendNight_ = 0;
  if (run_.phase == RUN_IDLE) sender_ = PROTO_NONE;  // a run under way goes on with its module
}

void CleanScheduler::setSender(const AcProtocol &p) {
  sender_ = p.id();
  p.cleanDuration(cleanMinS_, cleanMaxS_);
}

void CleanScheduler::enter(CleanRunPhase phase) {
  run_.phase = phase;
  run_.phase_ms = 0;
  phaseStartMs_ = millis();
  runChanged_ = true;
}

void CleanScheduler::closeNight(const Config &c, CleanResult why) {
  if (!(run_.flags & RUN_F_NIGHT_OPEN)) return;
  run_.flags &= static_cast<uint8_t>(~RUN_F_NIGHT_OPEN);
  decide(run_.night, c.clean_weekday, why);
  recordChanged_ = true;
}

void CleanScheduler::finish(CleanRestore how) {
  run_.phase = RUN_IDLE;
  run_.flags = 0;
  resumed_ = false;
  sender_ = PROTO_NONE;
  runChanged_ = true;
  rec_.restore = how;
  cleanRecordSeal(rec_);
  recordChanged_ = true;
}

// The minutes counter of the unit's remote went back: the remote was used.
bool CleanScheduler::remoteUsed(const AcProtocol &p) {
  const int16_t m = p.remoteMinutes();
  if (m < 0) return false;
  const uint32_t now = millis();
  bool used = false;
  if (irLast_ >= 0) {
    const uint32_t elapsed = (now - irMs_) / 60000;
    const uint32_t step = static_cast<uint32_t>((m - irLast_ + 60) % 60);
    used = elapsed < 58 && step > elapsed + 1;
  }
  irLast_ = m;
  irMs_ = now;
  return used;
}

void CleanScheduler::userCommand(bool powerOrMode, bool accepted) {
  if (run_.phase == RUN_IDLE || (run_.flags & RUN_F_CANCEL)) return;
  // While the settings are written back any command that was taken ends it, else the next try would overwrite it.
  if (!powerOrMode && !(accepted && run_.phase == RUN_RESTORE)) return;
  // Between the scheduler's own power off and the start, a refused command changes nothing: cancelling would leave the
  // unit off.
  if (!accepted && (run_.phase == RUN_POWER_OFF || run_.phase == RUN_SETTLE)) return;
  run_.flags |= RUN_F_CANCEL;
  runChanged_ = true;
}

bool CleanScheduler::takeRunChanged() {
  const bool changed = runChanged_;
  runChanged_ = false;
  if (changed) cleanRunSeal(run_);
  return changed;
}

void CleanScheduler::resume(const CleanRun &r) {
  if (!cleanRunValid(r)) {
    if (rec_.restore == RESTORE_PENDING) finish(RESTORE_RESTART);
    return;
  }
  run_ = r;
  resumed_ = true;
  irLast_ = -1;
  lastTickMs_ = millis();
  phaseStartMs_ = lastTickMs_;
  applyMs_ = lastTickMs_;
}

// The slot found a unit that is on and can be set back. True when a run has begun; else why says what stopped it.
bool CleanScheduler::startRun(int32_t night, AcProtocol &p, CleanResult &why) {
  CleanRun run = {};
  if (!p.restoreSnapshot(run.snap)) {
    why = CLEAN_NO_LINK;
    return false;
  }
  String err;
  const bool offFirst = p.cleanNeedsOff();
  if (offFirst) {
    ClimateCommand off;
    off.mode = CL_OFF;
    if (!p.apply(off, err)) {
      why = CLEAN_REFUSED;
      return false;
    }
  } else if (!p.startSelfClean(err)) {
    why = CLEAN_REFUSED;
    return false;
  }
  run.night = static_cast<uint16_t>(night);
  run.flags = RUN_F_NIGHT_OPEN | (offFirst ? RUN_F_POWERED_OFF : 0);
  run_ = run;
  setSender(p);
  resumed_ = false;
  irLast_ = -1;
  remoteUsed(p);  // the counter before anything of ours
  lastTickMs_ = millis();
  enter(offFirst ? RUN_POWER_OFF : RUN_SENDING);
  return true;
}

bool CleanScheduler::runTick(Config &c, time_t utc, AcProtocol *p, bool blocked) {
  const uint32_t now = millis();
  const uint32_t dt = now - lastTickMs_;
  lastTickMs_ = now;
  run_.phase_ms += dt;
  if (run_.phase == RUN_AWAIT || run_.phase == RUN_CLEANING) run_.clean_ms += dt;
  runChanged_ = true;

  if (run_.flags & RUN_F_CANCEL) {
    // A start that is queued still decides its night once the module knows what became of it (below).
    if (run_.phase != RUN_SENDING) {
      closeNight(c, run_.phase <= RUN_SETTLE ? CLEAN_REPLACED : CLEAN_NO_LINK);
      finish(RESTORE_CANCELLED);
      return false;
    }
  }

  if (resumed_) {
    const bool clock = utc > CLEAN_TIME_VALID;
    // The clock after a restart may be a little behind the stored time: the gap counts either way.
    const bool stale = clock && std::abs(static_cast<int32_t>(static_cast<uint32_t>(utc) - run_.utc)) >
                                    static_cast<int32_t>(CLEAN_RESUME_GAP_S);
    const bool here = clock && !stale && p && !blocked && p->id() == run_.snap.proto;
    if (!here) {
      if (stale || run_.phase_ms >= CLEAN_RESTORE_WAIT_MS) {
        closeNight(c, CLEAN_NO_LINK);
        finish(RESTORE_RESTART);
      }
      return false;
    }
    resumed_ = false;
    setSender(*p);
    // A start is not carried on over a restart: after the scheduler's own power off the unit is set back at once. One
    // that was queued may have gone out, so the unit is asked.
    if (run_.phase == RUN_POWER_OFF || run_.phase == RUN_SETTLE) {
      closeNight(c, CLEAN_NO_LINK);
      enter(RUN_RESTORE);
    } else if (run_.phase == RUN_SENDING) {
      enter(RUN_AWAIT);
    } else {
      phaseStartMs_ = now;
    }
  }
  if (utc > CLEAN_TIME_VALID) run_.utc = static_cast<uint32_t>(utc);

  if (!isSender(p) && !blocked) {  // another protocol runs now, or none
    closeNight(c, CLEAN_NO_LINK);
    finish(RESTORE_FAILED);
    return false;
  }
  const bool here = isSender(p) && !blocked && p->linkUp();
  // A status that arrived in this phase.
  const bool fresh = here && p->state().valid && static_cast<int32_t>(p->state().ms - phaseStartMs_) > 0;
  const ClMode mode = fresh ? p->state().mode : CL_OFF;
  const int8_t clean = here ? p->selfCleanRunning() : -1;
  if (here && remoteUsed(*p)) {
    userCommand();
    return false;  // handled on the next tick
  }

  switch (run_.phase) {
    case RUN_POWER_OFF:
      if (fresh && mode == CL_OFF) {
        enter(RUN_SETTLE);
      } else if (run_.phase_ms >= CLEAN_OFF_WAIT_MS) {
        closeNight(c, CLEAN_NO_REPLY);
        enter(RUN_RESTORE);
      }
      break;
    case RUN_SETTLE:
      if (run_.phase_ms >= CLEAN_SETTLE_MS && fresh) {
        String err;
        if (mode != CL_OFF) {  // switched on again, not by the scheduler
          closeNight(c, CLEAN_REPLACED);
          finish(RESTORE_CANCELLED);
        } else if (p->startSelfClean(err)) {
          enter(RUN_SENDING);
        } else {
          closeNight(c, CLEAN_REFUSED);
          enter(RUN_RESTORE);
        }
      } else if (run_.phase_ms >= CLEAN_SEND_WAIT_MS) {
        closeNight(c, CLEAN_NO_LINK);
        enter(RUN_RESTORE);
      }
      break;
    case RUN_SENDING: {
      // Until the frame is out the snapshot follows the unit, so that the latest settings are the ones restored.
      RestoreSnap latest = {};
      CleanSend o = isSender(p) ? p->selfCleanOutcome() : CSEND_NO_LINK;
      if (o == CSEND_PENDING) {
        if (run_.phase_ms < CLEAN_SEND_WAIT_MS) {
          if (!(run_.flags & RUN_F_POWERED_OFF) && here && p->restoreSnapshot(latest)) run_.snap = latest;
          break;
        }
        o = CSEND_NO_LINK;
      }
      closeNight(c, resultOf(o));
      if (run_.flags & RUN_F_CANCEL) {
        finish(RESTORE_CANCELLED);
      } else if (o == CSEND_SENT) {
        run_.clean_ms = 0;
        enter(RUN_AWAIT);
      } else if (run_.flags & RUN_F_POWERED_OFF) {
        enter(RUN_RESTORE);
      } else {
        finish(RESTORE_NONE);  // nothing was changed
      }
      break;
    }
    case RUN_AWAIT:
      if (fresh && mode == CL_OFF) run_.flags |= RUN_F_SEEN_OFF;
      if (clean == 1) {
        closeNight(c, CLEAN_SENT);
        enter(RUN_CLEANING);
      } else if (run_.phase_ms >= CLEAN_RUN_WAIT_MS) {
        // Never seen running: a unit that is on was not touched. One that is off is set back only if the scheduler
        // switched it off itself or it reports no clean; with the clean state unknown it is never switched on.
        closeNight(c, CLEAN_NO_LINK);
        if (!fresh) finish(RESTORE_FAILED);
        else if (mode != CL_OFF) finish(RESTORE_NONE);
        else if ((run_.flags & RUN_F_POWERED_OFF) || clean == 0) enter(RUN_RESTORE);
        else finish(RESTORE_TIMED_OUT);
      }
      break;
    case RUN_CLEANING: {
      const uint32_t minS = cleanMinS_, maxS = cleanMaxS_;
      if (fresh && mode == CL_OFF) run_.flags |= RUN_F_SEEN_OFF;
      if (run_.clean_ms >= maxS * 1000) {
        finish(RESTORE_TIMED_OUT);
      } else if (fresh && mode != CL_OFF && (run_.flags & RUN_F_SEEN_OFF) && run_.clean_ms >= CLEAN_REMOTE_SETTLE_MS) {
        finish(RESTORE_CANCELLED);
      } else if (fresh && clean == 0) {
        if (run_.clean_ms < minS * 1000) finish(RESTORE_INTERRUPTED);
        else if (mode == CL_OFF) enter(RUN_RESTORE);
        else finish(RESTORE_CANCELLED);
      }
      break;
    }
    case RUN_RESTORE:
      if (run_.phase_ms >= CLEAN_RESTORE_WAIT_MS) {
        finish(run_.attempts ? RESTORE_FAILED : RESTORE_TIMED_OUT);
        break;
      }
      if (!fresh) break;
      if (run_.attempts) {
        if (mode == run_.snap.mode && static_cast<int32_t>(p->state().ms - applyMs_) > 0) {
          finish(RESTORE_DONE);
          break;
        }
        if (now - applyMs_ < CLEAN_RETRY_MS) break;
      }
      if (mode != CL_OFF) {
        // Never went off: nothing to do. In another mode: somebody else has set it.
        finish(mode != run_.snap.mode ? RESTORE_CANCELLED : RESTORE_NONE);
      } else if (run_.attempts >= CLEAN_RESTORE_TRIES) {
        finish(RESTORE_FAILED);
      } else {
        String err;
        run_.attempts++;
        applyMs_ = now;
        p->restoreApply(run_.snap, err);  // a refusal is one of the tries; the status decides
      }
      break;
    default:
      finish(RESTORE_FAILED);
      break;
  }
  return false;
}

bool CleanScheduler::tick(Config &c, time_t utc, AcProtocol *p, bool blocked) {
  const bool outside = recordChanged_;
  recordChanged_ = false;
  // A run under way comes before everything else: no clock and a schedule that was switched off do not strand it, and
  // no new start is made while it lasts.
  if (run_.phase != RUN_IDLE) {
    runTick(c, utc, p, blocked);
    const bool changed = outside || recordChanged_;
    recordChanged_ = false;
    return changed;
  }
  if (outside) return true;
  // A queued start decides its night when the module knows what became of it, whatever the settings say by then.
  if (sendNight_) {
    const CleanSend o = isSender(p) ? p->selfCleanOutcome() : CSEND_NO_LINK;
    if (o == CSEND_PENDING) return false;
    decide(sendNight_, c.clean_weekday, resultOf(o));
    return true;
  }
  if (utc <= CLEAN_TIME_VALID) return false;  // no clock, no clean
  if (!c.clean_enabled) {
    waitNight_ = 0;
    return false;
  }
  const int32_t night = latestNight(c, utc);
  const bool open = utc - slotInstant(c, night) < CLEAN_WINDOW_S;

  // A new or changed schedule is in force from now; a wait that began under the old one is forgotten.
  if (!c.clean_armed_since && supported(p)) {
    c.clean_armed_since = static_cast<uint32_t>(utc);
    waitNight_ = 0;
  }

  bool changed = false;
  // A window that closed without the night being used is a skip.
  if (waitNight_ && (night != waitNight_ || !open)) {
    decide(waitNight_, c.clean_weekday, waitWhy_);
    changed = true;
  }
  if (!supported(p)) return changed;

  // So is one that closed while nothing could decide it. On the seventh night of a week that had no skip there is no
  // night left to make it up, so nothing is recorded.
  const int32_t closed = open ? night - 1 : night;
  const int32_t cycle = cycleOf(closed, c.clean_weekday);
  if (closed > rec_.last_day && inForce(c, cycle, c.clean_armed_since) && !doneInWeek(c, cycle) &&
      (closed - cycle < 6 || rec_.retry_cycle == cycle)) {
    decide(closed, c.clean_weekday, CLEAN_MISSED);
    changed = true;
  }
  if (!open || !eligible(c, night, c.clean_armed_since)) return changed;

  CleanResult why;
  if (blocked) why = CLEAN_BUSY;
  else if (!p->linkUp() || !p->state().valid) why = CLEAN_NO_LINK;
  else if (p->selfCleanRunning() == 1 || (p->state().mode != CL_OFF && !p->restoreSupported())) why = CLEAN_RUNNING;
  else if (p->state().mode != CL_OFF) {
    if (startRun(night, *p, why)) {
      waitNight_ = 0;
      return changed;
    }
  } else {
    String err;
    if (p->startSelfClean(err)) {
      waitNight_ = 0;
      sendNight_ = night;
      setSender(*p);
      return changed;
    }
    why = CLEAN_REFUSED;
  }
  if (why == CLEAN_RUNNING) {
    decide(night, c.clean_weekday, why);
    return true;
  }
  waitNight_ = night;  // may still work later in the window
  waitWhy_ = why;
  return changed;
}

std::string CleanScheduler::nextText(const Config &c, time_t utc) const {
  if (utc <= CLEAN_TIME_VALID) return std::string();
  int32_t night = latestNight(c, utc);
  if (utc - slotInstant(c, night) >= CLEAN_WINDOW_S) night++;
  // A schedule that is not armed yet will be from the next tick on.
  const uint32_t armedSince = c.clean_armed_since ? c.clean_armed_since : static_cast<uint32_t>(utc);
  // Two weeks hold the next slot day even when this week's is used up.
  for (int i = 0; i < 14; i++, night++)
    if (eligible(c, night, armedSince)) {
      const time_t slot = slotInstant(c, night);
      struct tm parts;
      localtime_r(&slot, &parts);
      return std::string(&"SunMonTueWedThuFriSat"[3 * (parts.tm_wday % 7)], 3) + " " + formatTime(parts);
    }
  return std::string();
}

std::string CleanScheduler::statusText(const Config &c, time_t utc, const AcProtocol *p) const {
  std::string s = "Next self clean: ";
  if (!supported(p)) s += "not supported";
  else if (!c.clean_enabled) s += "off";
  else if (utc <= CLEAN_TIME_VALID) s += "no time";
  else s += nextText(c, utc);
  s += " / last: ";
  int32_t day;
  uint8_t result;
  lastDecision(c, day, result);
  if (result == CLEAN_NONE) s += "none";
  else s += formatDay(day) + " - " + fromFlash(cleanResultName(result));
  if (restoreOf(day) != RESTORE_NONE) s += std::string(", ") + fromFlash(cleanRestoreName(restoreOf(day)));
  if (storeFailed_ && configWriteCount() == writesAtFailure_)
    s += " / not stored in settings (no intact record or flash write failed)";
  return s;
}

std::string CleanScheduler::json(const Config &c, time_t utc, const AcProtocol *p) const {
  const std::string next = supported(p) && c.clean_enabled ? nextText(c, utc) : std::string();
  int32_t day;
  uint8_t result;
  lastDecision(c, day, result);
  const std::string last = result == CLEAN_NONE ? std::string() : formatDay(day);
  // Every string here is made of letters, digits, spaces and - : / ( ), so none needs escaping.
  std::string j = std::string("{\"enabled\":") + (c.clean_enabled ? "true" : "false");
  j += std::string(",\"supported\":") + (supported(p) ? "true" : "false");
  j += ",\"next\":" + (next.empty() ? std::string("null") : "\"" + next + "\"");
  j += ",\"last\":" + (last.empty() ? std::string("null") : "\"" + last + "\"");
  j += std::string(",\"last_result\":\"") + fromFlash(cleanResultName(result)) + "\"";
  j += std::string(",\"restore\":\"") + fromFlash(cleanRestoreName(restoreOf(day))) + "\"";
  return j + ",\"text\":\"" + statusText(c, utc, p) + "\"}";
}
