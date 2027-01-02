// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of src/cleansched.cpp: the weekly self clean with a fake protocol module.
// Built with NO_SITE_SECRETS so the site values of src/secrets.h do not take part.
// Build and run: sh test/native/run.sh
#include "cleansched.h"
#include "vault.h"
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
  bool busy() const override { return false; }
  KeyMask failedKeys() const override { return 0; }
  void numbered(uint16_t) override {}
  uint16_t unfinished() const override { return 0; }
  const ClimateState &state() const override { return st; }
  uint32_t caps() const override { return capsValue; }
  void targetRange(ClMode, float &lo, float &hi) const override { lo = 16; hi = 30; }
  // A unit that can be set back after a clean.
  bool restores = false, needsOff = false;
  int8_t cleaningNow = -1;
  int16_t remote = -1;
  int applies = 0, restoresSent = 0;
  uint8_t more[3] = {};  // data[8..10] of the snapshot this unit gives
  uint8_t got[3] = {};   // and of the one it was given back
  bool offWorks = true, restoreWorks = true, runsAfterStart = true;
  bool restoreSupported() const override { return restores; }
  bool cleanNeedsOff() const override { return needsOff; }
  void cleanDuration(uint32_t &minS, uint32_t &maxS) const override { minS = 20 * 60; maxS = 50 * 60; }
  int8_t selfCleanRunning() const override { return cleaningNow; }
  int16_t remoteMinutes() const override { return remote; }
  bool restoreSnapshot(RestoreSnap &out) const override {
    if (st.mode == CL_OFF) return false;
    out = RestoreSnap{};
    out.proto = PROTO_AUX;
    out.mode = static_cast<int8_t>(st.mode);
    memcpy(out.data + 8, more, sizeof(more));
    return true;
  }
  bool restoreApply(const RestoreSnap &s, String &) override {
    restoresSent++;
    memcpy(got, s.data + 8, sizeof(got));
    if (restoreWorks) st.mode = static_cast<ClMode>(s.mode);
    return true;
  }
  bool apply(const ClimateCommand &c, String &) override {
    applies++;
    if (c.mode == CL_OFF && offWorks) st.mode = CL_OFF;
    return true;
  }
  void extrasJson(String &out) const override { out = "{}"; }
  bool applyExtra(const String &, const String &, String &) override { return true; }
  bool startSelfClean(String &err) override {
    if (!accept) { err = "no"; return false; }
    starts++;
    outcome = becomes;
    if (restores && becomes == CSEND_SENT && runsAfterStart) {  // the unit switches off and cleans
      st.mode = CL_OFF;
      cleaningNow = 1;
    }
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
  expect(has(s.statusText(c, SUNDAY_3 + 1, &p), "last: 2027-01-03 - start sent"),
         "status says sent");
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
  p.becomes = CSEND_REFUSED;
  expect(night(s, c, SUNDAY_3 + DAY, p) && p.starts == 2 && s.record().result == CLEAN_REFUSED && s.record().ok_day == 0,
         "refused by the unit: a skip");
  p.becomes = CSEND_SENT;
  expect(night(s, c, SUNDAY_3 + 2 * DAY, p) && p.starts == 3 && s.record().result == CLEAN_SENT, "retried: sent");
  night(s, c, SUNDAY_3 + 2 * DAY, p);
  expect(p.starts == 3, "no retry after a sent start");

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
  expect(has(s.statusText(c, SUNDAY_3 + 60, &p), "last: 2027-01-03 - start sent"),
         "status reports the stored date");
  expect(has(s.json(c, SUNDAY_3 + 60, &p),
             "\"last\":\"2027-01-03\",\"last_result\":\"start sent\""),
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
             "\"last\":\"2027-01-05\",\"last_result\":\"start sent\""),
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
  expect(configWrite(c) && vaultState() == VAULT_OK, "save succeeds, in the vault too");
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

// ---- A unit that is on at the slot.
// One run of the scheduler with the slot reached: seconds go by on both clocks, the unit reports each second.
struct Rig {
  Config c = config();
  Fake p;
  CleanScheduler s;
  time_t t = SUNDAY_3;
  bool reports = true;  // false: no new status
  explicit Rig(bool needsOff = false) {
    c.clean_armed_since = SUNDAY_3 - DAY;
    p.restores = true;
    p.needsOff = needsOff;
    p.st.mode = CL_COOL;
    p.st.ms = fake_ms;
  }
  bool second() {
    fake_ms += 1000;
    if (reports) p.st.ms = fake_ms;
    return s.tick(c, t++, &p, false);
  }
  void go(int seconds) {
    for (int i = 0; i < seconds; i++) second();
  }
  void begin() { s.tick(c, t++, &p, false); }
  // The unit ends its clean.
  void end() { p.cleaningNow = 0; }
  uint8_t restore() const { return s.record().restore; }
  uint8_t result() const { return s.record().result; }
};

static void onAtSlotIsRestored() {
  Rig r;
  r.begin();
  expect(r.p.starts == 1 && r.p.applies == 0 && r.s.running(), "a running unit is started directly");
  r.go(3);
  expect(r.result() == CLEAN_SENT && r.restore() == RESTORE_PENDING && r.p.restoresSent == 0, "sent, pending");
  expect(has(r.s.statusText(r.c, r.t, &r.p), "last: 2027-01-03 - start sent, pending"), "status says pending");
  r.go(31 * 60);
  expect(r.p.restoresSent == 0, "nothing while it cleans");
  r.end();
  r.go(5);
  expect(r.p.restoresSent == 1 && r.p.st.mode == CL_COOL && r.restore() == RESTORE_DONE && !r.s.running(),
         "set back once");
  expect(has(r.s.json(r.c, r.t, &r.p), "\"last_result\":\"start sent\",\"restore\":\"restored\""), "JSON outcome");
  r.go(120);
  expect(r.p.restoresSent == 1 && r.p.starts == 1, "once only");
}

// The snapshot bytes of the further Midea controls are kept with the record as they are.
static void snapshotBytesAreKept() {
  Rig r(true);
  r.p.more[0] = 0;
  r.p.more[1] = 50;
  r.p.more[2] = 0x6F;
  r.begin();
  r.go(31 * 60);
  r.end();
  r.go(5);
  expect(r.p.restoresSent == 1 && r.p.got[0] == 0 && r.p.got[1] == 50 && r.p.got[2] == 0x6F,
         "data[8..10] come back unchanged");
}

static void offAtSlotStaysOff() {
  Rig r(true);
  r.p.st.mode = CL_OFF;
  r.begin();
  r.go(3);
  expect(r.p.starts == 1 && r.p.applies == 0 && !r.s.running() && r.restore() == RESTORE_NONE, "off: no run");
  r.end();
  r.go(60);
  expect(r.p.restoresSent == 0 && r.p.st.mode == CL_OFF, "nothing is switched on");
}

static void offFirstAndSettle() {
  Rig r(true);
  r.begin();
  expect(r.p.applies == 1 && r.p.st.mode == CL_OFF && r.p.starts == 0, "power off first");
  r.go(20);  // one second to see it, 19 of the settle time
  expect(r.p.starts == 0, "no start before the lid is closed");
  r.go(2);
  expect(r.p.starts == 1, "start after 20 s off");
  r.go(31 * 60);
  r.end();
  r.go(5);
  expect(r.p.restoresSent == 1 && r.p.st.mode == CL_COOL && r.restore() == RESTORE_DONE, "set back");
}

static void alreadyCleaningIsSkipped() {
  Rig r;
  r.p.st.mode = CL_OFF;
  r.p.cleaningNow = 1;
  r.begin();
  expect(r.p.starts == 0 && r.result() == CLEAN_RUNNING && !r.s.running(), "already cleaning: skip");
}

static void startsThatDoNotHappen() {
  Rig never;
  never.p.runsAfterStart = false;
  never.begin();
  never.go(130);
  expect(never.restore() == RESTORE_NONE && never.p.restoresSent == 0 && !never.s.running() &&
             never.result() == CLEAN_SENT,
         "never seen running, still on: left alone");

  Rig wentOff;
  wentOff.p.runsAfterStart = false;
  wentOff.begin();
  wentOff.p.st.mode = CL_OFF;
  wentOff.p.cleaningNow = 0;
  wentOff.go(130);
  expect(wentOff.p.restoresSent == 1 && wentOff.restore() == RESTORE_DONE, "never seen running, off: set back");

  Rig unknown;
  unknown.p.runsAfterStart = false;
  unknown.begin();
  unknown.p.st.mode = CL_OFF;  // off, and whether it cleans is not known
  unknown.go(130);
  expect(unknown.p.restoresSent == 0 && unknown.restore() == RESTORE_TIMED_OUT && !unknown.s.running(),
         "never seen running, clean state unknown: nothing is switched on");

  Rig ownOff(true);
  ownOff.p.runsAfterStart = false;
  ownOff.begin();
  ownOff.go(160);
  expect(ownOff.p.restoresSent == 1 && ownOff.restore() == RESTORE_DONE,
         "never seen running after our own power off: set back");

  Rig refused;
  refused.p.becomes = CSEND_REFUSED;
  refused.begin();
  refused.go(3);
  expect(refused.result() == CLEAN_REFUSED && refused.restore() == RESTORE_NONE && refused.p.restoresSent == 0 &&
             !refused.s.running(),
         "refused with the unit on: snapshot dropped");

  const struct { CleanSend o; CleanResult r; } LOST[] = {{CSEND_REFUSED, CLEAN_REFUSED}, {CSEND_NO_REPLY, CLEAN_NO_REPLY},
                                                        {CSEND_REPLACED, CLEAN_REPLACED},
                                                        {CSEND_SILENCED, CLEAN_BUSY}, {CSEND_NO_LINK, CLEAN_NO_LINK}};
  for (const auto &lost : LOST) {
    Rig r(true);
    r.p.becomes = lost.o;
    r.begin();
    r.go(30);
    expect(r.result() == lost.r && r.p.restoresSent == 1 && r.p.st.mode == CL_COOL && r.restore() == RESTORE_DONE,
           "lost start after our power off: set back at once");
  }
  Rig notTaken(true);
  notTaken.p.accept = false;
  notTaken.begin();
  notTaken.go(30);
  expect(notTaken.result() == CLEAN_REFUSED && notTaken.p.restoresSent == 1 && notTaken.restore() == RESTORE_DONE,
         "module refuses the start after our power off: set back");

  Rig stillOn(true);
  stillOn.p.offWorks = false;
  stillOn.begin();
  stillOn.go(70);
  expect(stillOn.p.starts == 0 && stillOn.p.restoresSent == 0 && stillOn.result() == CLEAN_NO_REPLY &&
             stillOn.restore() == RESTORE_NONE && !stillOn.s.running(),
         "off never confirmed, still on: nothing to do");
}

static void userCommandCancels() {
  // Seconds into an AUX-like run: waiting for off, settling, start queued, waiting to run, cleaning, restoring.
  for (int step = 0; step < 6; step++) {
    Rig r(true);
    r.p.offWorks = step != 0;
    if (step == 2) r.p.becomes = CSEND_PENDING;
    if (step == 3) r.p.runsAfterStart = false;
    if (step == 5) r.p.restoreWorks = false;
    r.begin();
    if (step == 1) r.go(5);
    if (step == 2 || step == 3) r.go(25);
    if (step >= 4) r.go(60);
    if (step == 5) {
      r.go(25 * 60);
      r.end();
      r.go(3);
      expect(r.p.restoresSent == 1, "restoring");
    }
    const int sentBefore = r.p.restoresSent, startsBefore = r.p.starts;
    r.s.userCommand();
    r.go(2);
    if (step == 2) {
      expect(r.s.running(), "a queued start still decides its night");
      r.p.outcome = CSEND_SENT;
      r.go(2);
      expect(r.result() == CLEAN_SENT, "recorded as sent");
    }
    r.end();
    r.go(120);
    expect(!r.s.running() && r.restore() == RESTORE_CANCELLED && r.p.restoresSent == sentBefore &&
               r.p.starts == startsBefore,
           "cancelled: nothing more is sent");
  }
  Rig idle;
  idle.p.st.mode = CL_OFF;
  idle.s.userCommand();
  idle.begin();
  idle.go(3);
  expect(idle.restore() == RESTORE_NONE, "a command without a run changes nothing");
}

static void remoteAndEnds() {
  Rig on;
  on.begin();
  on.go(120);
  on.p.st.mode = CL_HEAT;  // the remote
  on.go(3);
  expect(on.restore() == RESTORE_CANCELLED && on.p.restoresSent == 0 && !on.s.running(), "switched on mid clean");

  Rig ir(true);
  ir.p.remote = 12;
  ir.begin();
  ir.go(120);
  ir.p.remote = 0;  // the counter went back: the remote was used
  ir.go(3);
  expect(ir.restore() == RESTORE_CANCELLED && ir.p.restoresSent == 0, "remote used");

  Rig wrap(true);
  wrap.p.remote = 59;
  wrap.begin();
  wrap.go(61);
  wrap.p.remote = 0;  // a minute later: the counter wraps
  wrap.go(31 * 60);
  wrap.end();
  wrap.go(5);
  expect(wrap.restore() == RESTORE_DONE, "a wrap is not a remote command");

  Rig early;
  early.begin();
  early.go(19 * 60);
  early.end();
  early.go(3);
  expect(early.restore() == RESTORE_INTERRUPTED && early.p.restoresSent == 0, "ended too soon");

  Rig never;
  never.begin();
  never.go(50 * 60 + 5);
  expect(never.restore() == RESTORE_TIMED_OUT && never.p.restoresSent == 0 && !never.s.running(), "no end: given up");
  never.end();
  never.go(60);
  expect(never.p.restoresSent == 0, "a late end restores nothing");

  Rig soon;
  soon.begin();
  soon.go(28 * 60);
  soon.end();
  soon.go(3);
  expect(soon.restore() == RESTORE_DONE, "the fake's own shortest clean is 20 minutes");

  Rig down;
  down.begin();
  down.go(25 * 60);
  down.p.link = false;
  down.end();
  down.go(5 * 60);
  expect(down.s.running() && down.p.restoresSent == 0, "link down across the end: wait");
  down.p.link = true;
  down.go(5);
  expect(down.restore() == RESTORE_DONE, "restored once the link is back");

  Rig module;
  module.begin();
  module.go(60);
  module.s.tick(module.c, module.t++, nullptr, false);
  module.go(3);
  expect(module.restore() == RESTORE_FAILED && module.p.restoresSent == 0 && !module.s.running(), "module changed");
}

static void restoreRetries() {
  Rig r;
  r.p.restoreWorks = false;
  r.begin();
  r.go(31 * 60);
  r.end();
  r.go(3);
  expect(r.p.restoresSent == 1, "first try");
  r.go(27);
  expect(r.p.restoresSent == 1, "not again within 30 s");
  r.go(5);
  expect(r.p.restoresSent == 2, "second try");
  r.go(100);
  expect(r.p.restoresSent == 3 && r.restore() == RESTORE_FAILED && !r.s.running(), "three tries, then failed");

  Rig second;
  second.p.restoreWorks = false;
  second.begin();
  second.go(31 * 60);
  second.end();
  second.go(10);
  second.p.restoreWorks = true;
  second.go(40);
  expect(second.p.restoresSent == 2 && second.restore() == RESTORE_DONE, "second try works");

  Rig other;
  other.p.restoreWorks = false;
  other.begin();
  other.go(31 * 60);
  other.end();
  other.go(3);
  other.p.st.mode = CL_HEAT;  // set by somebody else
  other.go(40);
  expect(other.restore() == RESTORE_CANCELLED && other.p.restoresSent == 1, "another mode: no retry");

  Rig silent;
  silent.begin();
  silent.go(31 * 60);
  silent.p.link = false;
  silent.end();
  silent.go(10);
  expect(silent.s.running(), "waits for the link");
  silent.go(20 * 60);
  expect(!silent.s.running() && silent.restore() == RESTORE_TIMED_OUT && silent.p.restoresSent == 0,
         "past the longest clean: nothing is switched on");
}

static void scheduleAndClock() {
  Rig r;
  r.begin();
  r.go(60);
  r.c.clean_enabled = 0;
  r.c.clean_armed_since = 0;
  r.go(31 * 60);
  r.end();
  r.go(5);
  expect(r.restore() == RESTORE_DONE, "a schedule switched off mid clean still restores");

  Rig moved;
  moved.begin();
  moved.go(60);
  moved.c.clean_weekday = 1;
  moved.c.clean_armed_since = 0;
  moved.t += DAY;  // Monday's slot while the run lasts
  moved.go(60);
  expect(moved.p.starts == 1 && moved.s.running(), "no new start while a run is under way");

  Rig jump;
  jump.begin();
  jump.go(60);
  jump.t += 3600;  // the clock is set
  jump.go(31 * 60);
  jump.end();
  jump.go(5);
  expect(jump.restore() == RESTORE_DONE, "a clock step does not count as time");
}

// What main.cpp keeps in RTC memory, read back by a new scheduler.
static void restarts() {
  Rig r;
  r.begin();
  r.go(25 * 60);
  expect(r.s.takeRunChanged() && !r.s.takeRunChanged(), "the run is to be stored, once per change");
  const CleanRun run = r.s.run();
  const CleanRecord rec = r.s.record();
  expect(cleanRunValid(run), "stored run is sealed");

  CleanScheduler again;
  again.restore(rec);
  again.resume(run);
  r.s = again;
  r.t += 30;
  r.go(8 * 60);
  r.end();
  r.go(5);
  expect(r.restore() == RESTORE_DONE && r.p.restoresSent == 1 && r.p.starts == 1, "carried on over a restart");

  Rig late;
  CleanScheduler stale;
  stale.restore(rec);
  stale.resume(run);
  late.s = stale;
  late.p.st.mode = CL_OFF;
  late.t = static_cast<time_t>(run.utc) + CLEAN_RESUME_GAP_S + 60;
  late.go(3);
  expect(!late.s.running() && late.restore() == RESTORE_RESTART && late.p.restoresSent == 0, "too long ago");

  CleanRun damaged = run;
  damaged.clean_ms++;
  CleanScheduler lost;
  lost.restore(rec);
  lost.resume(damaged);
  Rig after;
  expect(!lost.running() && lost.record().restore == RESTORE_RESTART, "pending without a run: restart");
  after.s = lost;
  after.p.st.mode = CL_OFF;
  expect(after.second(), "and that is to be stored");
  expect(has(after.s.statusText(after.c, after.t, &after.p), "not restored: restart"), "status says restart");

  CleanScheduler nobody;
  nobody.restore(rec);
  nobody.resume(run);
  Config c = config();
  time_t t = static_cast<time_t>(run.utc);
  for (int i = 0; i < 700; i++) {
    fake_ms += 1000;
    nobody.tick(c, t++, nullptr, false);
  }
  expect(!nobody.running() && nobody.record().restore == RESTORE_RESTART, "no module after the restart");

  // A clock a little behind the stored time is not a long gap.
  Rig behind;
  CleanScheduler slow;
  slow.restore(rec);
  slow.resume(run);
  behind.s = slow;
  behind.p.st.mode = CL_OFF;
  behind.p.cleaningNow = 1;
  behind.t = static_cast<time_t>(run.utc) - 30;
  behind.go(3);
  expect(behind.s.running(), "clock behind by 30 s: carried on");

  // Stopped between power off and the start: set back.
  Rig off(true);
  off.begin();
  off.go(5);
  off.s.takeRunChanged();
  CleanScheduler settle;
  settle.restore(off.s.record());
  settle.resume(off.s.run());
  off.s = settle;
  off.go(5);
  expect(off.p.starts == 0 && off.p.restoresSent == 1 && off.restore() == RESTORE_DONE &&
             off.result() == CLEAN_NO_LINK,
         "restart before the start: set back");
}

// Which commands of a user end a run (cleansched.h, userCommand).
static void whichCommandsCancel() {
  for (int settle = 0; settle < 2; settle++) {
    Rig r(true);
    r.p.offWorks = settle != 0;
    r.begin();
    r.go(5);
    r.s.userCommand(true, false);
    r.s.userCommand(false, true);
    r.go(2);
    expect(r.s.running(), "a refused power command or another command before the start: the run goes on");
    r.s.userCommand(true, true);
    r.go(2);
    expect(!r.s.running() && r.restore() == RESTORE_CANCELLED, "a taken power command cancels");
  }
  Rig refused;
  refused.begin();
  refused.go(60);
  refused.s.userCommand(false, true);
  refused.go(2);
  expect(refused.s.running(), "another command during the clean: the run goes on");
  refused.s.userCommand(true, false);
  refused.go(2);
  expect(refused.restore() == RESTORE_CANCELLED, "a refused power command during the clean cancels");

  for (int accepted = 0; accepted < 2; accepted++) {
    Rig r;
    r.p.restoreWorks = false;
    r.begin();
    r.go(31 * 60);
    r.end();
    r.go(3);
    r.s.userCommand(false, accepted != 0);
    r.go(100);
    expect(r.p.restoresSent == (accepted ? 1 : 3) &&
               r.restore() == (accepted ? RESTORE_CANCELLED : RESTORE_FAILED),
           "another command while the settings are written back cancels if taken");
  }
}

// A start of a self clean by command (clean_start) counts as a command without power or mode, userCommand(false, taken):
// idle and during the clean it changes nothing, while the settings are written back a taken one ends the run.
static void commandStart() {
  Rig idle;
  idle.p.st.mode = CL_OFF;
  idle.s.userCommand(false, true);
  idle.begin();
  idle.go(3);
  expect(idle.restore() == RESTORE_NONE && idle.p.starts == 1, "idle: the weekly clean goes on as planned");
  Rig during;
  during.begin();
  during.go(60);
  during.s.userCommand(false, true);
  during.go(2);
  expect(during.s.running(), "during a run: it goes on");
  Rig back;
  back.p.restoreWorks = false;
  back.begin();
  back.go(31 * 60);
  back.end();
  back.go(3);
  back.s.userCommand(false, true);
  back.go(100);
  expect(back.p.restoresSent == 1 && back.restore() == RESTORE_CANCELLED, "during a restore: the restore ends");
}

int main() {
  for (int i = 0; i < 4096; i++) fakeFlash.mem[i] = static_cast<uint8_t>(i * 7);  // sector 0 is never blank (vault.cpp)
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
  zone("UTC0");
  onAtSlotIsRestored();
  snapshotBytesAreKept();
  offAtSlotStaysOff();
  offFirstAndSettle();
  alreadyCleaningIsSkipped();
  startsThatDoNotHappen();
  userCommandCancels();
  whichCommandsCancel();
  commandStart();
  remoteAndEnds();
  restoreRetries();
  scheduleAndClock();
  restarts();
  printf("cleansched: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
