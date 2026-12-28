// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of src/cleansched.cpp: the weekly self clean with a fake protocol module.
// Built with NO_SITE_SECRETS so the site values of src/secrets.h do not take part.
// Build and run: sh test/native/run.sh
#include "cleansched.h"
#include <cstdlib>

uint32_t fake_ms = 1000;
EspStub ESP;

static int fails = 0, checks = 0;
static void expect(bool ok, const char *what) { checks++; if (!ok) { fails++; printf("FAIL: %s\n", what); } }
static bool has(const std::string &s, const char *part) { return s.find(part) != std::string::npos; }

// 03:00 UTC of Sunday 2027-01-03; 2027-01-03 is local day 20821 since 1970-01-01.
static const time_t SUNDAY_3 = 1798945200;
static const time_t DAY = 86400;

class Fake : public AcProtocol {
 public:
  uint32_t capsValue = CAP_SELF_CLEAN;
  bool link = true;
  bool accept = true;
  int starts = 0;
  CleanSend becomes = CSEND_SENT;  // what a queued start turns into
  CleanSend outcome = CSEND_NONE;
  CleanSend selfCleanOutcome() const override { return outcome; }
  ClimateState st = {};
  Fake() { st.valid = true; st.mode = CL_OFF; }
  ProtoId id() const override { return PROTO_AUX; }
  const char *name() const override { return "AUX"; }
  LineSettings line() const override { return LineSettings{4800, 8, 'E', 1}; }
  void begin() override {}
  void end() override {}
  void loop() override {}
  bool linkUp() const override { return link; }
  const ClimateState &state() const override { return st; }
  uint32_t caps() const override { return capsValue; }
  void targetRange(ClMode, float &lo, float &hi) const override { lo = 16; hi = 30; }
  bool apply(const ClimateCommand &, String &) override { return true; }
  void extrasJson(String &out) const override { out = "{}"; }
  bool applyExtra(const String &, const String &, String &) override { return true; }
  bool startSelfClean(String &err) override {
    if (!accept) { err = "no"; return false; }
    starts++;
    outcome = becomes;
    return true;
  }
  size_t probe(uint8_t *, size_t) const override { return 0; }
  bool frameSeen() const override { return true; }
  void setListenOnly(bool) override {}
  void setPaused(bool) override {}
  uint32_t trafficCount() const override { return 0; }
};

// The scheduler takes local time from the C library, as on the dongle after setTZ(cfg.time_zone).
static void zone(const char *rule) {
  setenv("TZ", rule, 1);
  tzset();
}

static Config config() {
  Config c;
  configDefaults(c);
  return c;
}

// Two ticks a second apart: the first queues a start, the second reads what became of it.
static bool night(CleanScheduler &s, Config &c, time_t t, Fake &p) {
  const bool first = s.tick(c, t, &p, false);
  const bool second = s.tick(c, t + 1, &p, false);
  return first || second;
}

static void slotWithUnitOff() {
  Config c = config();
  Fake p;
  CleanScheduler s;
  expect(!s.tick(c, SUNDAY_3 - 1, &p, false) && p.starts == 0, "a second before the slot: nothing");
  expect(!s.tick(c, SUNDAY_3, &p, false) && p.starts == 1, "slot, unit off: start, not yet recorded");
  expect(s.tick(c, SUNDAY_3 + 1, &p, false), "recorded once sent");
  expect(s.record().result == CLEAN_SENT && s.record().ok_day == 20821 && cleanRecordValid(s.record()), "record");
  expect(has(s.statusText(c, SUNDAY_3 + 1, &p), "last: 2027-01-03 - start sent (not confirmed by the unit)"),
         "status says sent, not confirmed");
  expect(!s.tick(c, SUNDAY_3 + 2, &p, false) && p.starts == 1, "not twice in the slot");
  for (int d = 1; d <= 6; d++) night(s, c, SUNDAY_3 + d * DAY, p);
  expect(p.starts == 1, "no further start that week");
  expect(night(s, c, SUNDAY_3 + 7 * DAY, p) && p.starts == 2, "next week's slot: start");
}

static void pendingAndDropped() {
  Config c = config();
  Fake p;
  p.becomes = CSEND_PENDING;
  CleanScheduler s;
  expect(!night(s, c, SUNDAY_3, p) && p.starts == 1 && s.record().result == CLEAN_NONE, "pending: nothing recorded");
  p.outcome = CSEND_NO_REPLY;
  expect(s.tick(c, SUNDAY_3 + 60, &p, false) && s.record().result == CLEAN_NO_REPLY && s.record().ok_day == 0,
         "dropped: a skip with the reason");
  p.becomes = CSEND_SENT;
  expect(night(s, c, SUNDAY_3 + DAY, p) && p.starts == 2 && s.record().result == CLEAN_SENT, "retried: sent");
  night(s, c, SUNDAY_3 + 2 * DAY, p);
  expect(p.starts == 2, "no retry after a sent start");

  p.becomes = CSEND_PENDING;
  CleanScheduler gone;
  gone.tick(c, SUNDAY_3, &p, false);
  expect(gone.tick(c, SUNDAY_3 + 1, nullptr, false) && gone.record().result == CLEAN_NO_LINK,
         "module gone while pending: skip");
}

// Windows nobody decided: no time, no module, a reboot after the window.
static void missedWindowIsRetried() {
  Config c = config();
  Fake p;
  c.clean_armed_since = SUNDAY_3 - DAY;  // the schedule was in force before the slot
  CleanScheduler noTime;
  noTime.tick(c, 0, &p, false);
  expect(noTime.tick(c, SUNDAY_3 + 7200, &p, false) && noTime.record().result == CLEAN_MISSED && p.starts == 0,
         "no time through the window: missed");
  expect(night(noTime, c, SUNDAY_3 + DAY, p) && p.starts == 1, "made up the next night");

  CleanScheduler noUnit;
  expect(!noUnit.tick(c, SUNDAY_3, nullptr, false), "no module: nothing recorded yet");
  expect(noUnit.tick(c, SUNDAY_3 + CLEAN_WINDOW_S, &p, false) && noUnit.record().result == CLEAN_MISSED,
         "module back after the window: missed");

  p.link = false;
  CleanScheduler before;
  before.tick(c, SUNDAY_3, &p, false);
  p.link = true;
  CleanScheduler after;
  after.restore(before.record());
  expect(after.tick(c, SUNDAY_3 + 3600, &p, false) && after.record().result == CLEAN_MISSED,
         "reboot after the window: missed");
  expect(night(after, c, SUNDAY_3 + DAY, p) && p.starts == 2, "retried after the reboot");
}

// A first setup in mid-week: nothing is missed or retried before the chosen slot.
static void freshInstallWaitsForTheSlot() {
  Config c = config();
  Fake p;
  CleanScheduler s;
  const time_t wednesday = SUNDAY_3 + 3 * DAY + 7 * 3600;  // 10:00
  expect(!s.tick(c, wednesday, &p, false) && c.clean_armed_since == wednesday, "armed by the first tick");
  expect(has(s.statusText(c, wednesday, &p), "Next self clean: Sun 2027-01-10 03:00 / last: none"), "next slot");
  for (int d = 4; d <= 6; d++) {
    expect(!s.tick(c, SUNDAY_3 + d * DAY, &p, false), "no start on a later night of that week");
    expect(!s.tick(c, SUNDAY_3 + d * DAY + CLEAN_WINDOW_S, &p, false), "nothing missed");
  }
  expect(p.starts == 0 && c.clean_armed_since == wednesday, "nothing sent, armed once");
  expect(night(s, c, SUNDAY_3 + 7 * DAY, p) && p.starts == 1, "the chosen slot: start");
}

// A schedule that was changed or switched on again (armed time back to 0, as settingsApply leaves it).
static void scheduleChangeWaitsForTheSlot() {
  Config c = config();
  Fake p;
  p.st.mode = CL_COOL;
  CleanScheduler s;
  expect(s.tick(c, SUNDAY_3, &p, false) && s.record().result == CLEAN_RUNNING, "skip, a retry is due");
  p.st.mode = CL_OFF;
  c.clean_armed_since = 0;  // switched off and on again before the retry
  expect(!s.tick(c, SUNDAY_3 + 7 * 3600, &p, false), "armed again");
  expect(!s.tick(c, SUNDAY_3 + DAY, &p, false) && p.starts == 0, "the old retry is not run");

  c.clean_weekday = 3;  // moved to Wednesday, on Thursday
  c.clean_armed_since = 0;
  expect(!s.tick(c, SUNDAY_3 + 4 * DAY + 7 * 3600, &p, false), "armed again");
  for (int d = 5; d <= 9; d++) expect(!s.tick(c, SUNDAY_3 + d * DAY, &p, false), "nothing before Wednesday");
  expect(p.starts == 0, "nothing sent");
  expect(night(s, c, SUNDAY_3 + 10 * DAY, p) && p.starts == 1, "the chosen slot: start");
}

// The dongle had no power over a slot the schedule was in force for.
static void armedSlotMissed() {
  Config c = config();
  Fake p;
  CleanScheduler before;
  before.tick(c, SUNDAY_3 - DAY, &p, false);
  CleanScheduler after;
  expect(after.tick(c, SUNDAY_3 + 7 * 3600, &p, false) && after.record().result == CLEAN_MISSED && p.starts == 0,
         "missed");
  expect(night(after, c, SUNDAY_3 + DAY, p) && p.starts == 1, "retried the next night");
}

// A power loss clears the RTC record; the stored date still refuses a second start.
static void powerLossAfterSending() {
  Config c = config();
  c.clean_sent_day = 20821;
  c.clean_armed_since = SUNDAY_3 - DAY;
  Fake p;
  CleanScheduler s;
  expect(!s.tick(c, SUNDAY_3 + 60, &p, false) && p.starts == 0, "same date: no second start");
  expect(has(s.statusText(c, SUNDAY_3 + 60, &p), "last: 2027-01-03 - start sent (not confirmed by the unit)"),
         "status reports the stored date");
  expect(has(s.json(c, SUNDAY_3 + 60, &p),
             "\"last\":\"2027-01-03\",\"last_result\":\"start sent (not confirmed by the unit)\""),
         "JSON reports the stored date");
  for (int d = 1; d <= 6; d++) s.tick(c, SUNDAY_3 + d * DAY, &p, false);
  expect(p.starts == 0 && s.record().result == CLEAN_NONE, "the week counts as done");
  expect(night(s, c, SUNDAY_3 + 7 * DAY, p) && p.starts == 1, "next week: start");
}

static void runningIsSkippedAndRetried() {
  Config c = config();
  Fake p;
  p.st.mode = CL_COOL;
  CleanScheduler s;
  expect(s.tick(c, SUNDAY_3, &p, false) && p.starts == 0 && s.record().result == CLEAN_RUNNING, "unit on: skip");
  p.st.mode = CL_OFF;
  expect(!s.tick(c, SUNDAY_3 + 60, &p, false) && p.starts == 0, "switched off after the slot: not that night");
  expect(has(s.statusText(c, SUNDAY_3 + 60, &p), "Next self clean: Mon 2027-01-04 03:00 / last: 2027-01-03 "
                                                  "- skipped: unit running"),
         "status names the retry");
  expect(night(s, c, SUNDAY_3 + DAY, p) && p.starts == 1 && s.record().result == CLEAN_SENT, "next night: start");
}

static void sevenSkipsThenNextWeek() {
  Config c = config();
  Fake p;
  p.st.mode = CL_HEAT;
  CleanScheduler s;
  int decided = 0;
  for (int d = 0; d < 7; d++)
    if (s.tick(c, SUNDAY_3 + d * DAY, &p, false)) decided++;
  expect(decided == 7 && p.starts == 0, "seven nights skipped");
  expect(has(s.statusText(c, SUNDAY_3 + 6 * DAY + CLEAN_WINDOW_S, &p), "Next self clean: Sun 2027-01-10 03:00"),
         "then the next weekly slot");
  p.st.mode = CL_OFF;
  expect(night(s, c, SUNDAY_3 + 7 * DAY, p) && p.starts == 1, "next weekly slot: start");
}

static void noTimeNoClean() {
  Config c = config();
  Fake p;
  CleanScheduler s;
  expect(!s.tick(c, 0, &p, false) && !s.tick(c, CLEAN_TIME_VALID, &p, false) && p.starts == 0, "no time: nothing");
  expect(has(s.statusText(c, 0, &p), "Next self clean: no time / last: none"), "status says no time");
  expect(has(s.json(c, 0, &p), "\"next\":null"), "no next time in the JSON");
}

static void rebootInTheSameNight() {
  Config c = config();
  Fake p;
  CleanScheduler first;
  night(first, c, SUNDAY_3, p);
  CleanScheduler second;
  second.restore(first.record());
  expect(!second.tick(c, SUNDAY_3 + 120, &p, false) && p.starts == 1, "no second start after a reboot");

  CleanRecord bad = first.record();
  bad.ok_day++;
  CleanScheduler third;
  third.restore(bad);
  expect(third.record().result == CLEAN_NONE, "a damaged record is ignored");
}

static void unsupportedNever() {
  Config c = config();
  Fake p;
  p.capsValue = 0;
  CleanScheduler s;
  for (int d = 0; d < 15; d++) {
    expect(!s.tick(c, SUNDAY_3 + d * DAY, &p, false), "unsupported: no record");
    s.tick(c, SUNDAY_3 + d * DAY + CLEAN_WINDOW_S, &p, true);
  }
  expect(p.starts == 0 && s.record().result == CLEAN_NONE, "unsupported: never");
  expect(has(s.statusText(c, SUNDAY_3, &p), "not supported") && has(s.statusText(c, SUNDAY_3, nullptr),
                                                                   "not supported"),
         "status says not supported");
  expect(!s.tick(c, SUNDAY_3, nullptr, false), "no module: nothing");
}

static void linkDownAndBlocked() {
  Config c = config();
  Fake p;
  p.link = false;
  CleanScheduler s;
  expect(!s.tick(c, SUNDAY_3, &p, false), "link down: wait within the window");
  expect(s.tick(c, SUNDAY_3 + CLEAN_WINDOW_S, &p, false) && s.record().result == CLEAN_NO_LINK && p.starts == 0,
         "link down for the whole window: skip");
  p.link = true;
  expect(night(s, c, SUNDAY_3 + DAY, p) && p.starts == 1, "retried the next night");

  CleanScheduler late;
  expect(!late.tick(c, SUNDAY_3, &p, true) && p.starts == 1, "blocked: nothing is sent");
  expect(night(late, c, SUNDAY_3 + 300, p) && p.starts == 2, "free again inside the window: start");

  CleanScheduler blocked;
  blocked.tick(c, SUNDAY_3, &p, true);
  expect(blocked.tick(c, SUNDAY_3 + CLEAN_WINDOW_S, &p, true) && blocked.record().result == CLEAN_BUSY &&
             p.starts == 2,
         "blocked for the whole window: skip");

  p.accept = false;
  CleanScheduler refused;
  refused.tick(c, SUNDAY_3, &p, false);
  expect(refused.tick(c, SUNDAY_3 + CLEAN_WINDOW_S, &p, false) && refused.record().result == CLEAN_REFUSED,
         "refused by the module: skip");
}

static void settingsOfTheSlot() {
  Config c = config();
  Fake p;
  c.clean_enabled = 0;
  CleanScheduler s;
  expect(!s.tick(c, SUNDAY_3, &p, false) && p.starts == 0, "off");
  expect(has(s.statusText(c, SUNDAY_3, &p), "Next self clean: off"), "status off");

  c = config();
  zone("<-05>5");  // 03:00 local is 08:00 UTC
  expect(!s.tick(c, SUNDAY_3, &p, false), "03:00 UTC is 22:00 of Saturday there");
  expect(night(s, c, SUNDAY_3 + 5 * 3600, p) && p.starts == 1, "03:00 local");

  zone("UTC0");
  c = config();
  c.clean_weekday = 2;  // Tuesday
  c.clean_hour = 23;
  c.clean_minute = 55;
  CleanScheduler t;
  const time_t tuesday = SUNDAY_3 - 3 * 3600 + 2 * DAY + 23 * 3600 + 55 * 60;
  expect(has(t.statusText(c, SUNDAY_3, &p), "Next self clean: Tue 2027-01-05 23:55"), "next on the chosen day");
  p.link = false;
  t.tick(c, tuesday, &p, false);
  p.link = true;
  expect(night(t, c, tuesday + 400, p) && p.starts == 2, "a window that runs past midnight");
  expect(t.record().ok_day == 20823, "counted for the night it began in");
  expect(has(t.json(c, tuesday + 401, &p),
             "\"last\":\"2027-01-05\",\"last_result\":\"start sent (not confirmed by the unit)\""),
         "JSON last");
}

// A failed write of the scheduler's fields shows until any later save of the settings succeeds.
static void storeFailureNotice() {
  Config c = config();
  Fake p;
  CleanScheduler s;
  s.noteStored(false);
  expect(has(s.statusText(c, SUNDAY_3, &p), "not stored in settings"), "failure shown");
  fakeFlash.writeFails = true;
  expect(!configWrite(c), "save fails");
  expect(has(s.statusText(c, SUNDAY_3, &p), "not stored in settings"), "a failed save does not clear it");
  fakeFlash.writeFails = false;
  expect(configWrite(c), "save succeeds");
  expect(!has(s.statusText(c, SUNDAY_3, &p), "not stored in settings"), "cleared by the successful save");
}

static const char *const EASTERN = "EST5EDT,M3.2.0,M11.1.0";
static const time_t HOUR = 3600;

// The slot keeps its wall-clock time: 03:00 is 08:00 UTC in winter and 07:00 UTC in summer.
static void daylightSaving() {
  zone(EASTERN);
  Config c = config();
  Fake p;
  CleanScheduler s;
  const time_t sundayEvening = SUNDAY_3 - 7 * DAY + 19 * HOUR + 50 * 60;  // 2026-12-27 22:50 UTC
  expect(has(s.statusText(c, sundayEvening, &p), "Next self clean: Sun 2027-01-03 03:00"), "next, local");

  c.clean_armed_since = SUNDAY_3 - DAY;
  expect(!s.tick(c, SUNDAY_3 + 5 * HOUR - 1, &p, false) && p.starts == 0, "January: not before 08:00 UTC");
  expect(night(s, c, SUNDAY_3 + 5 * HOUR, p) && p.starts == 1 && s.record().ok_day == 20821, "January: 08:00 UTC");

  CleanScheduler july;
  const time_t inJuly = SUNDAY_3 + 182 * DAY;  // 2027-07-04, 03:00 UTC
  c.clean_armed_since = static_cast<uint32_t>(inJuly - DAY);
  expect(!july.tick(c, inJuly + 4 * HOUR - 1, &p, false) && p.starts == 1, "July: not before 07:00 UTC");
  expect(night(july, c, inJuly + 4 * HOUR, p) && p.starts == 2, "July: 07:00 UTC");
}

// Sunday 2027-03-14: the clock jumps from 02:00 to 03:00. A 02:30 slot is taken at 03:00.
static void skippedTime() {
  zone(EASTERN);
  Config c = config();
  c.clean_hour = 2;
  c.clean_minute = 30;
  const time_t day = SUNDAY_3 + 70 * DAY;
  c.clean_armed_since = static_cast<uint32_t>(day - DAY);
  Fake p;
  CleanScheduler s;
  expect(has(s.statusText(c, day - 6 * HOUR, &p), "Next self clean: Sun 2027-03-14 03:00"), "named as 03:00");
  expect(!s.tick(c, day + 4 * HOUR - 1, &p, false) && p.starts == 0, "nothing before the jump");
  expect(night(s, c, day + 4 * HOUR, p) && p.starts == 1 && s.record().ok_day == 20891, "03:00 EDT, 07:00 UTC");
}

// Sunday 2027-11-07: the clock goes from 02:00 back to 01:00. A 01:30 slot is taken once, the first time.
static void repeatedTime() {
  zone(EASTERN);
  Config c = config();
  c.clean_hour = 1;
  c.clean_minute = 30;
  const time_t day = SUNDAY_3 + 308 * DAY;
  c.clean_armed_since = static_cast<uint32_t>(day - DAY);
  Fake p;
  CleanScheduler s;
  expect(!s.tick(c, day + 2 * HOUR + 1800 - 1, &p, false) && p.starts == 0, "nothing before the first 01:30");
  expect(night(s, c, day + 2 * HOUR + 1800, p) && p.starts == 1, "first 01:30, 05:30 UTC");
  expect(!night(s, c, day + 3 * HOUR + 1800, p) && p.starts == 1, "not at the second 01:30");

  p.link = false;
  CleanScheduler down;
  down.tick(c, day + 2 * HOUR + 1800, &p, false);
  p.link = true;
  expect(down.tick(c, day + 3 * HOUR + 1800, &p, false) && down.record().result == CLEAN_NO_LINK && p.starts == 1,
         "the second 01:30 opens no second window");
}

// A retry on the night after the change keeps the wall-clock time.
static void retryAfterTheChange() {
  zone(EASTERN);
  Config c = config();
  c.clean_weekday = 6;  // Saturday 2027-03-13, the night before the change
  const time_t saturday = SUNDAY_3 + 69 * DAY + 5 * HOUR;  // 03:00 EST
  c.clean_armed_since = static_cast<uint32_t>(saturday - DAY);
  Fake p;
  p.st.mode = CL_COOL;
  CleanScheduler s;
  expect(s.tick(c, saturday, &p, false) && s.record().result == CLEAN_RUNNING, "unit on: skip");
  p.st.mode = CL_OFF;
  expect(has(s.statusText(c, saturday + 60, &p), "Next self clean: Sun 2027-03-14 03:00"), "next night, 03:00");
  const time_t sunday = SUNDAY_3 + 70 * DAY + 4 * HOUR;  // 03:00 EDT
  expect(!s.tick(c, sunday - 1, &p, false) && p.starts == 0, "not before");
  expect(night(s, c, sunday, p) && p.starts == 1, "07:00 UTC");
}

// A change of two hours (Antarctica/Troll, TZ.h line 225).
static void twoHourGap() {
  zone("<+00>0<+02>-2,M3.5.0/1,M10.5.0/3");
  Config c = config();
  c.clean_hour = 1;
  c.clean_minute = 30;
  const time_t jump = SUNDAY_3 + 84 * DAY - 2 * HOUR;  // 2027-03-28 01:00 UTC, the clock shows 03:00
  c.clean_armed_since = static_cast<uint32_t>(jump - DAY);
  Fake p;
  CleanScheduler s;
  expect(has(s.statusText(c, jump - HOUR, &p), "Next self clean: Sun 2027-03-28 03:00"), "named as 03:00");
  expect(!s.tick(c, jump - 1, &p, false) && p.starts == 0, "nothing before the jump");
  expect(night(s, c, jump, p) && p.starts == 1, "at the jump");
}

// A gap from 23:00 to midnight: a Sunday 23:30 slot is taken on Monday at 00:00 and counts for Sunday.
static void slotPushedPastMidnight() {
  zone("EST5EDT,M3.2.0/23,M11.1.0");
  Config c = config();
  c.clean_hour = 23;
  c.clean_minute = 30;
  const time_t jump = SUNDAY_3 + 71 * DAY + HOUR;  // 2027-03-15 04:00 UTC
  c.clean_armed_since = static_cast<uint32_t>(jump - DAY);
  Fake p;
  CleanScheduler s;
  expect(has(s.statusText(c, jump - HOUR, &p), "Next self clean: Mon 2027-03-15 00:00"), "named on Monday");
  expect(!s.tick(c, jump - 1, &p, false) && p.starts == 0, "nothing before the jump");
  expect(night(s, c, jump, p) && p.starts == 1 && s.record().ok_day == 20891, "counted for Sunday");
}

int main() {
  zone("UTC0");
  storeFailureNotice();
  slotWithUnitOff();
  pendingAndDropped();
  missedWindowIsRetried();
  freshInstallWaitsForTheSlot();
  scheduleChangeWaitsForTheSlot();
  armedSlotMissed();
  powerLossAfterSending();
  runningIsSkippedAndRetried();
  sevenSkipsThenNextWeek();
  noTimeNoClean();
  rebootInTheSameNight();
  unsupportedNever();
  linkDownAndBlocked();
  settingsOfTheSlot();
  daylightSaving();
  skippedTime();
  repeatedTime();
  retryAfterTheChange();
  twoHourGap();
  slotPushedPastMidnight();
  printf("cleansched: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
