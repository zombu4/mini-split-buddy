// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// cleansched.h - weekly self clean at night. It uses only protocol.h, the settings record and the C library (no
// network, no UART, no RTC memory), so the host tests compile it as it is; main.cpp feeds it the clock and the
// running module, keeps its record in RTC user memory and stores the date of a sent start and the time since which the
// schedule is in force in the settings.
//
// The week's slot is cfg.clean_weekday at cfg.clean_hour:clean_minute, local time by the C library's TZ setting (the
// rule of cfg.time_zone, netmgr.cpp), daylight saving included; a time that a change of the clock skips is taken at the
// first moment after the gap, one that it repeats at its first occurrence. Within CLEAN_WINDOW_S after that time a unit
// that is off and answering is told to start its self clean. The night counts as used only once the module reports that
// the frame went out; the unit does not confirm the clean. A running unit is left alone at once; a link or module that
// stays unavailable for the whole window counts the same way, as a skip. So does a window that passed with nothing to
// decide it (no power, no time, no module); that is recorded once time and module are there again. After a skip the
// same time is tried on each following night until a start is sent, up to the next week's slot: 7 nights in all. A
// night is decided once at most, and no date gets a second start.
//
// A week counts only if the schedule was in force at its slot time (cfg.clean_armed_since): after a first setup, after
// switching the schedule on, or after a change of day or time, nothing is started, missed or retried before the next
// chosen slot.
#pragma once
#include "config.h"
#include "proto/protocol.h"
#include <ctime>
#include <string>

static const time_t CLEAN_TIME_VALID = 1600000000;  // a later clock has been set by NTP (as in stateJson, web.cpp)
static const uint32_t CLEAN_WINDOW_S = 600;         // how long after the slot time the night can still be used

enum CleanResult : uint8_t {
  CLEAN_NONE = 0,  // no night decided yet
  CLEAN_SENT,      // the frame that starts a self clean was written to the unit
  CLEAN_RUNNING,   // skipped: the unit was on
  CLEAN_NO_LINK,   // skipped: no status from the unit, or the module stopped
  CLEAN_BUSY,      // skipped: detection, TCP bridge or listen only
  CLEAN_REFUSED,   // skipped: the module refused the start
  CLEAN_NO_REPLY,  // skipped: the unit did not answer, the frame was not sent
  CLEAN_REPLACED,  // skipped: a newer command took the place of the start
  CLEAN_MISSED,    // skipped: the window passed with no time or no module
};

// What survives a reboot: 16 bytes, so that it fits the RTC user memory left over (main.cpp). Days are local days
// since 1970-01-01, 0 = none.
struct CleanRecord {
  uint32_t magic;
  uint16_t last_day;     // the night decided last
  uint16_t ok_day;       // the night a start was sent last
  uint16_t retry_cycle;  // slot day of the week that had a skip
  uint8_t result;        // CleanResult of last_day
  uint8_t spare;
  uint32_t check;        // CRC-32 of the bytes before it
};
static_assert(sizeof(CleanRecord) == 16, "CleanRecord must fit RTC blocks 124..127");

void cleanRecordSeal(CleanRecord &r);  // fills magic and check
bool cleanRecordValid(const CleanRecord &r);

const char *cleanResultName(uint8_t result);  // "start sent (not confirmed by the unit)", "skipped: ...", "none"

class CleanScheduler {
 public:
  void restore(const CleanRecord &r);  // an invalid record is ignored
  const CleanRecord &record() const { return rec_; }

  // Call about once a second. utc is time(nullptr); p is the running module, nullptr if there is none; blocked: nothing
  // may be sent now (detection, TCP bridge, flash write). True when record() changed. c.clean_sent_day is the stored
  // date of the last sent start: it still holds when a power loss has cleared the record. c.clean_armed_since is set
  // here when it is 0 and a module can clean; the caller stores it.
  bool tick(Config &c, time_t utc, AcProtocol *p, bool blocked);

  // The outcome of the caller's last write of the scheduler's fields to the settings. A failure shows in the status
  // until a later write of the settings succeeds, whoever makes it (the record saved then holds these fields too).
  void noteStored(bool ok) {
    storeFailed_ = !ok;
    writesAtFailure_ = configWriteCount();
  }

  // "Next self clean: <day and time | off | not supported | no time> / last: <date and result | none>"
  std::string statusText(const Config &c, time_t utc, const AcProtocol *p) const;
  // The self_clean_schedule object of /api/v1/info and of the state document.
  std::string json(const Config &c, time_t utc, const AcProtocol *p) const;

 private:
  bool doneInWeek(const Config &c, int32_t cycle) const;
  bool eligible(const Config &c, int32_t night, uint32_t armedSince) const;
  // The night and result to report: the record's, or the stored date of a sent start if that is later.
  void lastDecision(const Config &c, int32_t &day, uint8_t &result) const;
  void decide(int32_t night, uint8_t weekday, CleanResult why);
  // "Sun 2027-01-03 03:00" of the next night that will be tried; "" if the clock is not set.
  std::string nextText(const Config &c, time_t utc) const;

  CleanRecord rec_ = {};
  int32_t waitNight_ = 0;  // a night inside its window that could not be used yet
  CleanResult waitWhy_ = CLEAN_NONE;
  int32_t sendNight_ = 0;  // a night whose start is queued in sender_ and not yet on the wire
  const AcProtocol *sender_ = nullptr;
  bool storeFailed_ = false;
  uint32_t writesAtFailure_ = 0;  // configWriteCount() when noteStored() was last called
};

CleanScheduler &cleanScheduler();  // the one the firmware runs
