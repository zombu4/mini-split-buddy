// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// cleansched.cpp - see cleansched.h.
#include "cleansched.h"
#include <cstdio>

namespace {

const uint32_t RECORD_MAGIC = 0xC1EA4E01;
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

std::string formatTime(const struct tm &parts, const char *format) {
  char b[32];
  return strftime(b, sizeof(b), format, &parts) ? std::string(b) : std::string();
}

// The date of a local day number (days since 1970-01-01).
std::string formatDay(int32_t day) {
  const time_t t = static_cast<time_t>(day * DAY_S);
  struct tm parts;
  gmtime_r(&t, &parts);  // the number already counts local days: no offset is applied again
  return formatTime(parts, "%Y-%m-%d");
}

bool supported(const AcProtocol *p) { return p && (p->caps() & CAP_SELF_CLEAN); }

// Why the module did not send the frame, as the result of the night.
CleanResult resultOf(CleanSend o) {
  switch (o) {
    case CSEND_SENT: return CLEAN_SENT;
    case CSEND_RUNNING: return CLEAN_RUNNING;
    case CSEND_SILENCED: return CLEAN_BUSY;
    case CSEND_NO_REPLY: return CLEAN_NO_REPLY;
    case CSEND_REPLACED: return CLEAN_REPLACED;
    default: return CLEAN_NO_LINK;  // CSEND_NO_LINK, or CSEND_NONE after the module started again
  }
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

const char *cleanResultName(uint8_t result) {
  switch (result) {
    case CLEAN_SENT: return "start sent (not confirmed by the unit)";
    case CLEAN_RUNNING: return "skipped: unit running";
    case CLEAN_NO_LINK: return "skipped: no link";
    case CLEAN_BUSY: return "skipped: busy";
    case CLEAN_REFUSED: return "skipped: refused";
    case CLEAN_NO_REPLY: return "skipped: no reply";
    case CLEAN_REPLACED: return "skipped: replaced by a command";
    case CLEAN_MISSED: return "skipped: missed (no time / no unit)";
    default: return "none";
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

void CleanScheduler::decide(int32_t night, uint8_t weekday, CleanResult why) {
  rec_.last_day = static_cast<uint16_t>(night);
  rec_.result = why;
  if (why == CLEAN_SENT) rec_.ok_day = static_cast<uint16_t>(night);
  else rec_.retry_cycle = static_cast<uint16_t>(cycleOf(night, weekday));
  cleanRecordSeal(rec_);
  waitNight_ = 0;
  sendNight_ = 0;
  sender_ = nullptr;
}

bool CleanScheduler::tick(Config &c, time_t utc, AcProtocol *p, bool blocked) {
  // A queued start decides its night when the module knows what became of it, whatever the settings say by then.
  if (sendNight_) {
    const CleanSend o = p == sender_ ? p->selfCleanOutcome() : CSEND_NO_LINK;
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
  else if (p->state().mode != CL_OFF) why = CLEAN_RUNNING;  // never interrupted
  else {
    String err;
    if (p->startSelfClean(err)) {
      waitNight_ = 0;
      sendNight_ = night;
      sender_ = p;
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
      return formatTime(parts, "%a %Y-%m-%d %H:%M");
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
  else s += formatDay(day) + " - " + cleanResultName(result);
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
  j += std::string(",\"last_result\":\"") + cleanResultName(result) + "\"";
  return j + ",\"text\":\"" + statusText(c, utc, p) + "\"}";
}
