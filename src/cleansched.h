// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// cleansched.h - weekly self clean at night. It uses only protocol.h, the settings record and the C library (no
// network, no UART, no RTC memory), so the host tests compile it as it is; main.cpp feeds it the clock and the
// running module, keeps its two records in RTC user memory and stores the date of a sent start and the time since
// which the schedule is in force in the settings.
//
// The week's slot is cfg.clean_weekday at cfg.clean_hour:clean_minute, local time by the C library's TZ setting (the
// rule of cfg.time_zone, netmgr.cpp), daylight saving included; a time that a change of the clock skips is taken at the
// first moment after the gap, one that it repeats at its first occurrence. Within CLEAN_WINDOW_S after that time an
// answering unit is told to start its self clean. The night counts as used only once the module reports that the frame
// went out; a unit that answers that it refuses it counts as a skip. A unit that is already cleaning is left alone; a
// link or module that stays unavailable for the whole window counts the same way, as a skip. So does a window that
// passed with nothing to decide it (no power, no time, no module); that is recorded once time and module are there
// again. After a skip the same time is tried on each following night until a start is sent, up to the next week's slot:
// 7 nights in all. A night is decided once at most, and no date gets a second start.
//
// A week counts only if the schedule was in force at its slot time (cfg.clean_armed_since): after a first setup, after
// switching the schedule on, or after a change of day or time, nothing is started, missed or retried before the next
// chosen slot.
//
// A unit that is on at the slot is cleaned only by a module that can set it back (AcProtocol::restoreSupported());
// other modules leave it alone and the night is a skip. The scheduler takes a snapshot of the unit's settings, switches
// it off first where the protocol needs that (cleanNeedsOff()), starts the clean, waits for the unit to report it
// running and then ended, and sets the snapshot again. Nothing is restored after a power or mode command of a user, a
// remote change seen in the status, an end sooner than the protocol's shortest clean, or no end by the longest one
// (cleanDuration()). A unit whose clean state is unknown is not switched on. Units that were off at the slot stay off.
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
  CLEAN_REFUSED,   // skipped: the module or the unit refused the start
  CLEAN_NO_REPLY,  // skipped: the unit did not answer, the frame was not sent
  CLEAN_REPLACED,  // skipped: a newer command took the place of the start
  CLEAN_MISSED,    // skipped: the window passed with no time or no module
};

// What became of the settings of a unit that was on when its self clean was started.
enum CleanRestore : uint8_t {
  RESTORE_NONE = 0,  // nothing to restore
  RESTORE_PENDING,   // the clean or the restore is under way
  RESTORE_DONE,
  RESTORE_CANCELLED,    // a user command or a change by the remote
  RESTORE_INTERRUPTED,  // the clean ended too soon
  RESTORE_FAILED,
  RESTORE_RESTART,    // the dongle restarted and could not carry on
  RESTORE_TIMED_OUT,  // no end of the clean was seen in time
};

// Where a self clean of a unit that was on has got to.
enum CleanRunPhase : uint8_t {
  RUN_IDLE = 0,
  RUN_POWER_OFF,  // power off sent, waiting for a status that says off
  RUN_SETTLE,     // off; the unit closes its lid before it takes the clean
  RUN_SENDING,    // the start is queued in the module
  RUN_AWAIT,      // the start went out, waiting for the unit to report the clean
  RUN_CLEANING,
  RUN_RESTORE,
};

// The run under way, kept in RTC user memory so that a soft restart can carry it on: 48 bytes.
struct CleanRun {
  uint32_t magic;
  uint8_t phase;  // CleanRunPhase
  uint8_t flags;  // RUN_F_* (cleansched.cpp)
  uint8_t attempts;  // restores sent
  uint8_t spare;
  uint16_t night;  // the local day the run belongs to
  uint16_t spare2;
  uint32_t phase_ms;  // time spent in the phase
  uint32_t clean_ms;  // time since the start went out
  uint32_t utc;       // when this was last written
  RestoreSnap snap;
  uint32_t check;  // CRC-32 of the bytes before it
};
static_assert(sizeof(CleanRun) == 48, "CleanRun must fit RTC blocks 32..43");

void cleanRunSeal(CleanRun &r);
bool cleanRunValid(const CleanRun &r);

static const uint32_t CLEAN_OFF_WAIT_MS = 60000;      // for a status that says off
// The Della indoor unit closes its lid after switching off and takes the clean only then (owner, 2026-12-27).
static const uint32_t CLEAN_SETTLE_MS = 20000;
static const uint32_t CLEAN_SEND_WAIT_MS = 120000;    // for the module to send the start
static const uint32_t CLEAN_RUN_WAIT_MS = 120000;     // for the unit to report the clean running
static const uint32_t CLEAN_REMOTE_SETTLE_MS = 60000; // a status of "on" sooner than this may be older than the start
static const uint32_t CLEAN_RETRY_MS = 30000;         // between two restores
static const uint8_t CLEAN_RESTORE_TRIES = 3;
static const uint32_t CLEAN_RESTORE_WAIT_MS = 600000; // for the whole restore
static const uint32_t CLEAN_RESUME_GAP_S = 600;       // the longest restart a run is carried over

// What survives a reboot: 16 bytes, so that it fits the RTC user memory left over (main.cpp). Days are local days
// since 1970-01-01, 0 = none.
struct CleanRecord {
  uint32_t magic;
  uint16_t last_day;     // the night decided last
  uint16_t ok_day;       // the night a start was sent last
  uint16_t retry_cycle;  // slot day of the week that had a skip
  uint8_t result;        // CleanResult of last_day
  uint8_t restore;       // CleanRestore of last_day
  uint32_t check;        // CRC-32 of the bytes before it
};
static_assert(sizeof(CleanRecord) == 16, "CleanRecord must fit RTC blocks 124..127");

void cleanRecordSeal(CleanRecord &r);  // fills magic and check
bool cleanRecordValid(const CleanRecord &r);

const char *cleanResultName(uint8_t result);    // "start sent", "skipped: ...", "none"
const char *cleanRestoreName(uint8_t restore);  // "restored", "cancelled by user", ..., "none"

class CleanScheduler {
 public:
  void restore(const CleanRecord &r);  // an invalid record is ignored
  const CleanRecord &record() const { return rec_; }

  // Call about once a second. utc is time(nullptr); p is the running module, nullptr if there is none; blocked: nothing
  // may be sent now (detection, TCP bridge, flash write). True when record() changed. c.clean_sent_day is the stored
  // date of the last sent start: it still holds when a power loss has cleared the record. c.clean_armed_since is set
  // here when it is 0 and a module can clean; the caller stores it.
  // A run under way is handled first, whatever the clock or the schedule switch say.
  bool tick(Config &c, time_t utc, AcProtocol *p, bool blocked);

  // After restore(), with what RTC memory holds of a run. A run that cannot be carried on ends as RESTORE_RESTART.
  void resume(const CleanRun &r);
  // A command of a user (API, MQTT, web, raw frame, TCP bridge): the unit is left as the user wants it. A power or
  // mode command ends the restore whether the unit takes it or not, except a refused one between the scheduler's own
  // power off and the start; another command ends it only when taken while the settings are written back.
  void userCommand(bool powerOrMode = true, bool accepted = true);
  // The run to be kept in RTC memory; takeRunChanged() is true once after each change of it.
  const CleanRun &run() const { return run_; }
  bool takeRunChanged();
  bool running() const { return run_.phase != RUN_IDLE; }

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
  uint8_t restoreOf(int32_t day) const;
  void decide(int32_t night, uint8_t weekday, CleanResult why);
  // "Sun 2027-01-03 03:00" of the next night that will be tried; "" if the clock is not set.
  std::string nextText(const Config &c, time_t utc) const;

  bool runTick(Config &c, time_t utc, AcProtocol *p, bool blocked);
  bool startRun(int32_t night, AcProtocol &p, CleanResult &why);
  void enter(CleanRunPhase phase);
  void closeNight(const Config &c, CleanResult why);  // decides the run's night if nothing has yet
  void finish(CleanRestore how);
  bool remoteUsed(const AcProtocol &p);

  CleanRun run_ = {};
  bool runChanged_ = false;
  bool recordChanged_ = false;  // set outside tick(): the next tick() returns true
  bool resumed_ = false;        // run_ is from before a restart and has no module yet
  uint32_t lastTickMs_ = 0;
  uint32_t phaseStartMs_ = 0;
  uint32_t applyMs_ = 0;  // when the last restore was sent
  int16_t irLast_ = -1;
  uint32_t irMs_ = 0;
  CleanRecord rec_ = {};
  int32_t waitNight_ = 0;  // a night inside its window that could not be used yet
  CleanResult waitWhy_ = CLEAN_NONE;
  int32_t sendNight_ = 0;  // a night whose start is queued in sender_ and not yet on the wire
  // The module a run or a queued start belongs to, and the time its clean takes. Named by id: only the running module
  // exists (proto/registry.h).
  void setSender(const AcProtocol &p);
  bool isSender(const AcProtocol *p) const { return p && p->id() == sender_; }
  ProtoId sender_ = PROTO_NONE;
  uint32_t cleanMinS_ = 0, cleanMaxS_ = 0;
  bool storeFailed_ = false;
  uint32_t writesAtFailure_ = 0;  // configWriteCount() when noteStored() was last called
};

CleanScheduler &cleanScheduler();  // the one the firmware runs
