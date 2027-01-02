# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The automations engine (the automations design, section 7). Rules run on the server only.

One path for every action: a rule that fires writes its settings into automation_pending, one row a field, and the
dongle is flushed once it is reachable. A run on time, a run while the dongle was away and a run after a server stop
are the same code. No waiting setting ends by age.

The hooks that the message store calls (on_state, on_caps, on_online) never send and never wait: they note what
arrived and wake the engine. A command's answer comes through the very queue that calls them.
"""
import asyncio
import collections
import contextlib
import ctypes
import json
import logging
import math
import os
import sys
import time

from msbweb import autorules, data, limits, locks, timing
from msbweb.broker import BrokerError
from msbweb.db import Unavailable
from msbweb.messages import WATCH_SECONDS

log = logging.getLogger("msbweb.automations")

TICK = 30                # the longest the engine sleeps
STATE_FRESH = 5          # a state this young needs no asking before a setting is dropped
STATE_LIFE = 180         # an older state does not make a dongle reachable
ROOM_APART = 45          # seconds between the two samples a room rule needs
ROOM_AGAIN = 900         # a room rule fires at most once in this time
HYSTERESIS = 1.0         # degrees C
CONFIRM_WAIT = 150       # seconds of a reachable dongle before a command is sent again
SENDS = 4                # the first send and three more
BACKOFF, BACKOFF_MAX = 30, 900
SETTLE = 20              # as CLEAN_SETTLE_MS of the dongle
CLEAN_UNSEEN = 600       # no running flag this long after the start: "clean not reported"
# A flag still set after this no longer holds anything, by protocol (owner, 2027-01-01: "clearly 2 hours is too long",
# then "Per unit type"): Midea cleans took 31 to 33 min, AUX 63.1 to 63.9 min; Haier and TCL were never timed.
CLEAN_LONGEST = {"Midea": 45 * 60, "AUX": 75 * 60, "Haier": 75 * 60, "TCL": 75 * 60}
CLEAN_LONGEST_OTHER = 75 * 60     # a protocol that is not named above
CLEAN_HOLD = 600         # the dongle's restore after its weekly clean
# Owner, 2027-01-01, seen in the live test: after a clean an AUX unit cuts the dongle's port power about 2 minutes after
# its fan has stopped, so what waits goes out as soon as the end of the clean is seen.
CLEAN_HOLDS = {"AUX": 0}
CLEAN_NOTE = 30          # how often a clean that runs is noted in the database
SWITCH_UNKNOWN = -1      # switched_at: a switching command is under way, or what came before the upgrade is not known
OFF_AND_CLEAN = ('switched off: "switch off" and "self clean" cannot be in one rule. '
                 'Remove "switch off", then switch it on')
RUN_SAVE = 300
RUN_GAP = 180            # the most one pair of states counts
FLUSHES = 20             # dongles flushed side by side
CAPS_LIMIT = 60000
CLIMATE = ("power", "mode", "target", "fan", "swing")
HELD_WHILE_OFF = ("target", "fan", "swing", *autorules.FLAGS)
NOT_CONNECTED = "the dongle is not connected, the setting will follow"
# The dongle's 409 texts that say "not now" (src/apiv1.cpp, src/cloud.cpp, the protocol modules) and the server's own
# "offline". Any other 409 is the dongle refusing the value.
NOT_NOW = frozenset((
    "offline", "the dongle restarts", "an update is running", "not enough free memory", "safe mode",
    "protocol detection running", "no protocol active", "TCP bridge connected", "no status from the unit",
    "a command is under way", "a cleaning cycle is running", "cleaning: only power on is accepted", "already cleaning",
    "self clean already queued", "listen only", "no TX pin", "unit mode unknown"))
SPACING = 1              # between the commands of one split: the dongle takes one a second after a burst
# The answers that say a command was not taken: the dongle's refusals and the server's own before it publishes. After
# any other answer, or none, it may have been carried out.
REFUSED = frozenset((400, 404, 409, 413, 429, 503))
ASKED_LIFE = 60          # a state asked for longer ago than this is asked for again
# The steps of a clean whose start has not left the server.
UNSTARTED = (None, "off", "settle", "on")


def clock_synchronised():
    """Whether the system clock is synchronised: the kernel's own answer (adjtimex without a change, which needs no
    right), or systemd-timesyncd's mark. A development machine without the call counts as synchronised."""
    if not sys.platform.startswith("linux"):
        return True
    if os.path.exists("/run/systemd/timesync/synchronized"):
        return True
    try:
        buffer = ctypes.create_string_buffer(512)     # struct timex with modes = 0: nothing is set
        state = ctypes.CDLL(None, use_errno=True).adjtimex(buffer)
    except (OSError, AttributeError):
        return False
    return 0 <= state < 5                             # 5 is TIME_ERROR: not synchronised


def cleaning(state):
    """Whether the state shows a clean running. AUX: its clean bit with the power off."""
    if not isinstance(state, dict) or state.get("valid") is not True or not isinstance(state.get("extras"), dict):
        return False
    extras = state["extras"]
    return extras.get("self_clean") is True or extras.get("sterilize_clean") is True \
        or (extras.get("clean") is True and state.get("mode") == "off")


def clean_report(state):
    """True or False as the state says whether a clean runs, None where it does not say: without the link to the unit,
    or before the reading has been read again (a Midea dongle drops "self_clean" with the link, while "valid" stays)."""
    extras = state.get("extras")
    if state.get("valid") is not True or state.get("link") is not True or not isinstance(extras, dict) \
            or not {"self_clean", "sterilize_clean", "clean"} & extras.keys():
        return None
    return cleaning(state)


def indoor_fan(state):
    """(the indoor fan's speed 0-7 or None, the word for the journal) of an AUX state. "absent": the dongle sends no
    reading (older firmware, or no fresh big status); "unknown": one that does not count."""
    extras = state.get("extras")
    if not isinstance(extras, dict) or "indoor_fan" not in extras:
        return None, "absent"
    value = extras["indoor_fan"]
    if state.get("protocol") == "AUX" and state.get("valid") is True and state.get("link") is True \
            and type(value) is int and 0 <= value <= 7:
        return value, str(value)
    return None, "unknown"


def clean_longest(caps):
    """The seconds a clean of this dongle may take; caps is its capability document or None."""
    protocol = (caps or {}).get("protocol")
    return CLEAN_LONGEST.get(protocol, CLEAN_LONGEST_OTHER) if isinstance(protocol, str) else CLEAN_LONGEST_OTHER


def clean_hold(caps):
    """The seconds everything waits after a clean of this dongle."""
    protocol = (caps or {}).get("protocol")
    return CLEAN_HOLDS.get(protocol, CLEAN_HOLD) if isinstance(protocol, str) else CLEAN_HOLD


def value_refused(status, body):
    return status == 409 and str(body.get("error") or "") not in NOT_NOW


def switch_value(value):
    """True or False as the dongle reads the value of a switch (also sent as text), else None."""
    if type(value) is bool:
        return value
    text = str(value).strip().lower()
    if text in ("1", "on", "true", "yes"):
        return True
    if text in ("0", "off", "false", "no"):
        return False
    return None


def number(value):
    return type(value) in (int, float)


# One report of a dongle. at: when it was handled; received: when it came in, for what is only observed.
Seen = collections.namedtuple("Seen", "at state connection number ingress received")


class Automations:
    def __init__(self, db, store, commands, notify, clock=time.time, monotonic=time.monotonic,
                 synchronised=clock_synchronised, pause=asyncio.sleep):
        self.db, self.store, self.commands, self.notify = db, store, commands, notify
        self.clock, self.monotonic, self.synchronised, self.pause = clock, monotonic, synchronised, pause
        self.wake = asyncio.Event()
        self.hour = limits.new("automation_commands_dongle")
        self.rate = limits.new("automation_commands_server")
        self._pool = asyncio.Semaphore(FLUSHES)
        self._flushing = {}          # ref -> task
        self._again = set()          # refs that got a state while their flush ran
        self._pending = {}           # ref -> account id, of the dongles with waiting settings
        self._triggered = {}         # ref -> account id, of the dongles with a room or clean rule
        self._connection = {}        # ref -> number of its connection
        self._seen = {}              # ref -> Seen
        self._owner = {}             # ref -> account id
        self._events = collections.deque()
        self._caps = {}              # ref -> (account id, document) still to be stored
        self._run = collections.Counter()    # ref -> seconds not yet stored
        self._run_saved = self.monotonic()
        self._reset_at = {}          # ref -> when its filter count was last started again
        self._backoff = {}           # ref -> (not before, delay)
        self._paused = {}            # ref -> until
        self._paused_wall = {}       # ref -> the same end as stored: Unix seconds
        self._pause_unsaved = {}     # (ref, event) -> (account id, end, text) of a pause not stored yet
        self._pause_notice = {}      # (ref, event) -> (account id, text) of a pause's notice not in the outbox yet
        self._pauses_loaded = False  # what the database holds of pauses has been read
        self._pause_writes = asyncio.Lock()   # one write of a pause at a time
        self._deadline = {}          # ref -> when its flush wants to look again
        self._asked = {}             # ref -> when a state was asked for before dropping settings
        self._unconfirmed = {}       # (ref, field) -> since when the dongle was reachable without a confirmation
        self._sent_on = {}           # (ref, field) -> connection the command went over
        self._samples = {}           # rule id -> (connection, time of the first state beyond the level)
        self._power_at = {}          # ref -> time of the last automatic power change, read from the database at first
        self._flag = {}              # ref -> a clean was running at the last state that said
        self._flag_on = {}           # ref -> the connection that state came over
        self._clean_seen = {}        # ref -> when a clean was last seen running or ending (0: never)
        self._clean_unsaved = {}     # ref -> account id, of those still to be stored
        self._clean_stored = {}      # ref -> the time last stored
        self._flag_since = {}        # ref -> when the running flag was first seen
        self._commanded = {}         # ref -> when a person's command was last taken
        self._before_asked = {}      # ref -> (due of the clean, when a state was asked for to remember the unit by)
        self._watching = set()       # refs whose clean start was sent and that were seen without a break since
        self._ignore_clean = set()   # refs whose running flag has stayed too long
        self._cleaning = {}          # ref -> the last line logged of a rule's clean that was started
        self._fan = {}               # ref -> what was seen of the indoor fan during a running AUX clean of a rule
        self._fan_resumed = False    # the cleans that ran at the server's start are observed again
        self._tried = {}             # rule id -> day a next time was last looked for
        self._reports = collections.Counter()    # ref -> number of the last report
        self._before_send = {}       # ref -> the stamp taken as the command under way left (Store.stamp)
        self._sent_after = {}        # (ref, field) -> that stamp: only a report that arrived later confirms the value
        self._positive = {}          # ref -> when a running clean was last reported
        self._positive_unsaved = {}  # ref -> account id, of those still to be stored
        self._started = self.monotonic()
        self._retired = False        # rules that are not allowed any more have been switched off
        self.last_pass = None        # when the last pass ended without a failure
        self.held_back = lambda: False   # True while nothing may be run or sent (an upgrade is being checked)

    # ---------------------------------------------------------------- hooks of the message store: no waiting here
    def on_online(self, row, online):
        self._owner[row.ref] = row.account_id
        self._connection[row.ref] = self._connection.get(row.ref, 0) + 1
        if not online:
            self._seen.pop(row.ref, None)
            self._unsettle(row.ref)                           # time away uses up no resend
        if row.ref in self._cleaning and not online:
            self._log_clean(row.ref, None, False)
        if not online:
            self._fan_lost(row.ref)
        self.wake.set()

    def on_caps(self, row, document):
        self._owner[row.ref] = row.account_id
        self._caps[row.ref] = (row.account_id, document)
        self.wake.set()

    def on_state(self, row, state, ingress=None, received=None):
        ref, now = row.ref, self.monotonic()
        self._owner[ref] = row.account_id
        connection = self._connection.get(ref, 0)
        before = self._seen.get(ref)
        same = before is not None and before.connection == connection
        valid = state.get("valid") is True
        if same and valid and before.state.get("valid") is True and before.state.get("mode") not in (None, "off"):
            self._run[ref] += min(now - max(before.at, self._reset_at.get(ref, before.at)), RUN_GAP)
        self._reports[ref] += 1
        self._seen[ref] = Seen(now, state, connection, self._reports[ref],
                               self.store.stamp() if ingress is None else ingress,
                               now if received is None else received)
        if ref in self._cleaning:
            self._log_clean(ref, state, self.store.online(row))
        if ref in self._fan:
            self._note_fan(ref, state, self._seen[ref].received)
        flag = clean_report(state)
        if flag is not None:
            # A repeat after a longer gap than any clean takes is another clean.
            if not flag:
                self._flag_since.pop(ref, None)
            elif ref not in self._flag_since or self.clock() - self._clean_seen.get(ref, 0) > CLEAN_LONGEST_OTHER:
                self._flag_since[ref] = int(self.clock())
            was, on = self._flag.get(ref), self._flag_on.get(ref)
            if was and not flag:
                self._saw_clean(ref, row.account_id, ended=True)
            elif flag and ref not in self._ignore_clean:
                self._saw_clean(ref, row.account_id)
            self._flag[ref], self._flag_on[ref] = flag, connection
            if flag:
                self._positive[ref] = int(self.clock())
                # Also before the waiting settings are read after a start: the write finds its row or none.
                self._positive_unsaved[ref] = row.account_id
            if not flag:
                self._ignore_clean.discard(ref)
            if ref in self._triggered and on == connection and was != flag:
                self._events.append((ref, row.account_id, "clean", "started" if flag else "finished", connection, now))
        if ref in self._triggered:
            if valid and number(state.get("room")):
                self._events.append((ref, row.account_id, "room", state["room"], connection, now))
        if ref in self._flushing:
            self._again.add(ref)
        if ref in self._pending or ref in self._triggered:
            self.wake.set()

    def _log_clean(self, ref, state, online):
        """One line in the journal each time what a running clean is judged by changes."""
        if state is None:
            line = f"online={online}"
        else:
            extras = state.get("extras") if isinstance(state.get("extras"), dict) else {}
            keys = " ".join(f"{k}={extras[k] if type(extras.get(k)) is bool else 'other' if k in extras else 'absent'}"
                            for k in ("self_clean", "sterilize_clean", "clean"))
            line = (f"online={online} link={state.get('link') is True} valid={state.get('valid') is True} "
                    f"off={state.get('mode') == 'off'} {keys}")
        if self._cleaning.get(ref) != line:
            self._cleaning[ref] = line
            log.info("self clean of %s: %s", ref, line)

    # ---------------------------------------------------------------- the indoor fan during an AUX clean
    # Observation only, for the journal: no setting, condition or put-back depends on it.
    async def _observe_fan(self, account_id, row, resumed=False):
        """A rule's clean of an AUX unit runs: the dongle stays watched and its indoor fan is logged. resumed: the
        clean ran already before this observation, so a part of it was not seen."""
        ref = row.ref
        if ref not in self._fan:
            seen = self._seen.get(ref)
            # "at": when the newest report noted was received. "blind": the reading is missing just now.
            fan = self._fan[ref] = {"account": account_id, "word": None, "first": None, "last": None, "changes": 0,
                                    "disconnects": 0, "connected": True, "at": self.monotonic(), "blind": False,
                                    "gaps": int(resumed)}
            if seen:
                if self.monotonic() - seen.received > WATCH_SECONDS:
                    fan["gaps"] += 1
                fan["at"] = seen.received
                self._note_fan(ref, seen.state, seen.received)
        await self.store.keep_watched(row)

    def _note_fan(self, ref, state, at=None):
        """One line for the first report, for each change and for the first report after a disconnect. at: when the
        report was received, for one that is read again from memory. A silence longer than a watch lasts, a disconnect
        and a report without a reading are each a gap: the summary then calls the result inconclusive."""
        fan = self._fan[ref]
        value, word = indoor_fan(state)
        at = self.monotonic() if at is None else at
        if at - fan["at"] > WATCH_SECONDS and not fan["blind"]:
            fan["gaps"] += 1
        if value is None and not fan["blind"]:
            fan["gaps"] += 1
        fan["at"], fan["blind"] = at, value is None
        if not fan["connected"]:
            log.info("self clean of %s: indoor_fan reconnected: %s", ref, word)
        elif fan["word"] is None:
            log.info("self clean of %s: indoor_fan first: %s", ref, word)
        elif fan["word"] != word:
            log.info("self clean of %s: indoor_fan %s -> %s", ref, fan["word"], word)
        if fan["word"] not in (None, word):
            fan["changes"] += 1
        if fan["first"] is None:
            fan["first"] = word
        if value is not None:
            fan["last"] = (value, at)
        fan["word"], fan["connected"] = word, True

    def _fan_lost(self, ref):
        fan = self._fan.get(ref)
        if fan and fan["connected"]:
            fan["connected"] = False
            fan["disconnects"] += 1
            if not fan["blind"]:
                fan["gaps"], fan["blind"] = fan["gaps"] + 1, True
            log.info("self clean of %s: indoor_fan disconnected, last sample %s", ref, self._last_fan(fan))

    def _last_fan(self, fan):
        if fan["last"] is None:
            return "none"
        value, at = fan["last"]
        return f"{value} ({int(self.monotonic() - at)} s ago)"

    def _end_fan(self, ref, why):
        """The clean is over: the summary, and the server's watch ends."""
        fan = self._fan.pop(ref, None)
        if fan is None:
            return
        self.store.unkeep(ref)
        gaps = fan["gaps"] + (not fan["blind"] and self.monotonic() - fan["at"] > WATCH_SECONDS)
        # For the journal only: where the end an owner saw falls in a gap, these readings say nothing about it.
        log.info("self clean of %s: indoor_fan summary (%s): first %s, last sample %s, changes %s, disconnects %s, "
                 "gaps %s%s", ref, why, fan["first"] or "none", self._last_fan(fan), fan["changes"], fan["disconnects"],
                 gaps, ", inconclusive" if gaps or fan["last"] is None else "")

    async def _end_removed_fans(self):
        """A clean can be cancelled or its rule removed while the dongle is away: no flush says so then."""
        for ref, fan in list(self._fan.items()):
            rows = await data.pending(self.db, fan["account"], ref)
            if not any(p["field"] == "self_clean" and p["step"] == "running" for p in rows):
                self._end_fan(ref, "the clean was removed")

    async def _resume_fans(self):
        """After a server start: the AUX cleans the database holds as running."""
        for ref, account_id in list(self._pending.items()):
            rows = await data.pending(self.db, account_id, ref)
            if not any(p["field"] == "self_clean" and p["step"] == "running" for p in rows):
                continue
            row = await data.dongle(self.db, account_id, ref)
            caps = await self.capabilities(account_id, row) if row else None
            if caps and caps.get("protocol") == "AUX":
                await self._observe_fan(account_id, row, resumed=True)

    def _clean_gone(self, ref):
        """The row of a clean has been removed (the removal is committed): its observation ends."""
        self._cleaning.pop(ref, None)
        self._end_fan(ref, "the clean was removed")

    def _saw_clean(self, ref, account_id, ended=False):
        """What everything waits for after a clean is kept in the database too, so that a restart keeps it."""
        at = self._clean_seen[ref] = int(self.clock())
        if ended or at - self._clean_stored.get(ref, 0) >= CLEAN_NOTE:
            self._clean_unsaved[ref] = account_id

    def forget(self, login, ref=None):
        """A row is being removed or given a new login: what was known of its connection goes."""
        if ref is None:
            return
        for table in (self._seen, self._caps, self._backoff, self._deadline, self._asked,
                      self._flag, self._flag_on, self._clean_seen, self._clean_unsaved, self._clean_stored, self._power_at,
                      self._cleaning, self._flag_since, self._commanded, self._before_asked, self._before_send,
                      self._positive, self._positive_unsaved, self._reset_at):
            table.pop(ref, None)
        self._unsettle(ref)
        self._end_fan(ref, "the dongle was removed")
        self._connection[ref] = self._connection.get(ref, 0) + 1

    def _unsettle(self, ref):
        """The dongle was not seen: waiting for a confirmation starts again, and a clean may have run unseen."""
        self._watching.discard(ref)
        for key in [k for k in self._unconfirmed if k[0] == ref]:
            del self._unconfirmed[key]

    async def reset_filter(self, account_id, ref):
        """The filter was cleaned: the count starts again from this moment. Not while the count is being stored, nor
        while a reminder of the dongle is being consumed."""
        async with locks.dongle(ref), locks.run_hours(ref):
            self._reset_at[ref] = self.monotonic()
            self._run.pop(ref, None)                    # what is not yet stored goes too
            await data.set_dongle_settings(self.db, account_id, ref, run_seconds=0, filter_told=False,
                                           filter_event=None)

    # ---------------------------------------------------------------- the task
    async def run(self, ready=None):
        """ready: the start-up work the engine waits for."""
        warned = False
        while not self.synchronised():
            if not warned:
                log.warning("the system clock is not synchronised yet: no automation runs until it is")
                warned = True
            await self.pause(5)
        if ready is not None:
            await asyncio.wait([ready])
        loaded = False
        while True:
            while self.held_back():
                await self.pause(1)
            try:
                if not loaded:
                    await self.refresh()
                    loaded = True
                await self.tick()
                self.last_pass = int(self.clock())
                wait = await self._sleep_time()
            except (BrokerError, *Unavailable) as error:
                log.warning("automations not run: %s", error.__class__.__name__)
                wait = TICK
            except Exception:
                log.exception("automations not run")
                wait = TICK
            await self._pause_until_wake(wait)
            self.wake.clear()

    async def _pause_until_wake(self, wait):
        """Not asyncio.wait_for: before Python 3.12 it drops a cancel that comes in the turn in which the wake did, and
        the web app's stop then waits for this task for ever. asyncio.wait never drops one."""
        waiter = asyncio.ensure_future(self.wake.wait())
        try:
            await asyncio.wait([waiter], timeout=wait)
        finally:
            waiter.cancel()

    async def stop(self):
        for task in list(self._flushing.values()):
            task.cancel()
        await asyncio.gather(*self._flushing.values(), return_exceptions=True)
        try:
            await self._store_pauses()
            await self._store_positive()
            await self._store_clean()
            await self.save_run_hours(fire=False)
        except (BrokerError, *Unavailable) as error:
            log.warning("run hours not stored: %s", error.__class__.__name__)

    def locked(self, ref):
        """The dongle's lock: nothing of it fires or is sent while it is held."""
        return locks.dongle(ref)

    async def settle(self):
        """Until no flush is running."""
        while self._flushing:
            await asyncio.gather(*list(self._flushing.values()), return_exceptions=True)

    async def refresh(self):
        """Which dongles have waiting settings or rules that a state can fire."""
        if not self._retired:
            self._retired = True
            try:
                await self._retire_rules()
            except BaseException:
                self._retired = False
                raise
        # Added to, not replaced: a firing may queue a dongle while this reads. A flush drops one with nothing left.
        self._pending.update(await data.pending_dongles(self.db))
        self._triggered = await data.triggered_dongles(self.db)
        if not self._fan_resumed:
            await self._resume_fans()
            self._fan_resumed = True
        self.wake.set()

    async def _retire_rules(self):
        """Rules of an earlier release that hold "switch off" with "self clean": the clean would never run. They are
        switched off with the reason on them, and their owner is told."""
        def both(rule):
            return rule and rule["enabled"] and rule["actions"].get("power") is False \
                and rule["actions"].get("self_clean")

        for found in filter(both, await data.enabled_rules(self.db)):
            account_id, ref = found["account_id"], found["ref"]
            async with locks.dongle(ref):
                rule = await data.automation(self.db, account_id, ref, found["id"])
                if not both(rule):
                    continue
                async with self.db.transaction() as tx:
                    await data.update_automation(tx, account_id, rule["id"], enabled=False, next_due=None,
                                                 last_result=OFF_AND_CLEAN)
                    await data.delete_pending_of_rule(tx, account_id, ref, rule["id"])
                    note = await self._store_notice(tx, account_id, ref, f"retired:{rule['id']}",
                                                    f'The automation "{rule["name"]}" was {OFF_AND_CLEAN}.')
                self._deliver(note)

    async def _sleep_time(self):
        wait = TICK
        due = await data.next_due_time(self.db)
        if due is not None:
            wait = min(wait, due - self.clock())
        now = self.monotonic()
        for ref, when in self._deadline.items():
            # Only what tick() would flush: a passed time of another would be looked at again and again.
            if (ref in self._pending and ref in self._seen and ref not in self._flushing
                    and now >= self._paused.get(ref, 0)):
                wait = min(wait, when - now)
        return max(wait, 0.5)

    async def tick(self):
        """One pass: what arrived, what is due, and a flush of every dongle that may have something to send."""
        if not self.synchronised():
            return
        if not self._pauses_loaded:
            await self._load_pauses()           # before anything may be sent
        await self._store_caps()
        await self._store_positive()
        await self._store_clean()
        await self._end_removed_fans()
        await self._reschedule_marked()
        await self._events_now()
        await self._fire_due()
        await self._schedule_unscheduled()
        if self.monotonic() - self._run_saved >= RUN_SAVE:
            await self.save_run_hours()
        await self._filter_events()             # one that failed before is taken up again
        await self._store_pauses()              # whether the dongle is paused or not
        await self._end_pauses()
        await self._send_outbox()
        now = self.monotonic()
        for ref, account_id in list(self._pending.items()):
            if ref not in self._flushing and ref in self._seen and now >= self._paused.get(ref, 0):
                self._start_flush(account_id, ref)

    def _start_flush(self, account_id, ref):
        async def flush():
            try:
                async with self._pool:
                    async with locks.dongle(ref):
                        await self._flush(account_id, ref)
            except (BrokerError, *Unavailable) as error:
                log.warning("automations of a dongle not sent: %s", error.__class__.__name__)
            except Exception:
                log.exception("automations of a dongle not sent")

        def done(_):
            self._flushing.pop(ref, None)
            if ref in self._again:
                self._again.discard(ref)
                self.wake.set()

        task = self._flushing[ref] = asyncio.create_task(flush())
        task.add_done_callback(done)

    async def _store_caps(self):
        while self._caps:
            ref, (account_id, document) = self._caps.popitem()
            text = json.dumps(document, separators=(",", ":"))
            if len(text) <= CAPS_LIMIT:
                await data.set_dongle_settings(self.db, account_id, ref, caps=text)

    async def _store_clean(self):
        while self._clean_unsaved:
            ref, account_id = self._clean_unsaved.popitem()
            seen = self._clean_seen.get(ref, 0)
            self._clean_stored[ref] = seen
            await data.set_dongle_settings(self.db, account_id, ref, clean_seen=seen or None)

    async def _store_positive(self):
        """The last sight of a running clean, kept on its row for a restart."""
        for ref in list(self._positive_unsaved):
            await self._write_positive(ref)

    async def persist(self, ref):
        """Called by the intake right after a report, in the dongle's order. A write that fails stays to be done: tick()
        tries again. Where the server stops before one succeeds, the older time stays on the row, which can only make
        the clean count as out of sight for longer: the unit is then not put back, and the owner is told."""
        try:
            await self._write_positive(ref)
        except Unavailable as error:
            log.warning("the sight of a running clean is not stored yet: %s", error.__class__.__name__)

    async def _write_positive(self, ref):
        account_id, at = self._positive_unsaved.get(ref), self._positive.get(ref)
        if account_id is None or at is None:
            return
        await data.note_clean_running(self.db, account_id, ref, at, clean_longest(await self._clean_caps(account_id, ref)))
        if self._positive.get(ref) == at:       # a newer one that came meanwhile is still to be written
            self._positive_unsaved.pop(ref, None)

    async def _clean_caps(self, account_id, ref):
        """What says how long a clean of this dongle takes: its capability document, else the protocol of its last
        report."""
        if ref in self._caps:
            return self._caps[ref][1]
        held = (await data.dongle_settings(self.db, account_id, ref))["caps"]
        if held:
            return json.loads(held)
        seen = self._seen.get(ref)
        return {"protocol": seen.state.get("protocol")} if seen else None

    async def capabilities(self, account_id, row):
        """The dongle's capability document: the one of this run, else the last one stored, else None."""
        document = self.store.caps(row)
        if document is None:
            held = (await data.dongle_settings(self.db, account_id, row.ref))["caps"]
            document = json.loads(held) if held else None
        return document if document and document.get("protocol") else None

    # ---------------------------------------------------------------- zone, place and next times
    async def zone(self, account_id, ref, db=None):
        """(zone info or None, zone name or None, (latitude, longitude) or None) in force for a dongle. db: a
        transaction whose own changes are to be seen."""
        own = await data.dongle_settings(db or self.db, account_id, ref)
        account = await data.time_settings(db or self.db, account_id)
        name = own["timezone"] or account["timezone"]
        place = None
        for source in (own, account):
            if source["latitude"] is not None and source["longitude"] is not None:
                place = (source["latitude"], source["longitude"])
                break
        tz = timing.zone(name)
        return tz, name if tz else None, place

    async def next_time(self, account_id, rule, after, last_date):
        """(next_due, why there is none) of a clock or sun rule."""
        trigger = rule["trigger"]
        tz, _, place = await self.zone(account_id, rule["ref"])
        if tz is None:
            return None, "set your time zone first"
        if trigger["type"] == "time":
            found = timing.next_clock(trigger["at"], trigger["days"], tz, after, last_date)
            return (found[0], "") if found else (None, "no next time")
        if place is None:
            return None, "set your place first"
        found = timing.next_sun(trigger["event"], trigger["offset_min"], trigger["days"], tz, place, after, last_date)
        word = "sunrise" if trigger["event"] == "rise" else "sunset"
        return (found[0], "") if found else (None, f"no {word} in the next year")

    async def schedule(self, account_id, rule, after=None):
        """Stores the next time of a clock or sun rule, from now; another rule has none."""
        columns = await self._next_columns(account_id, rule, after)
        await data.update_automation(self.db, account_id, rule["id"], **columns)
        self.wake.set()
        return columns["next_due"]

    async def new_columns(self, account_id, rule, now):
        """The next time of a rule that is being added, counted from `now`: stored with the rule itself."""
        return await self._next_columns(account_id, {**rule, "last_date": None}, now)

    async def _next_columns(self, account_id, rule, after=None):
        due, why = None, ""
        if rule["trigger"]["type"] in ("time", "sun") and rule["enabled"]:
            after = self.clock() if after is None else after
            due, why = await self.next_time(account_id, rule, int(after), rule["last_date"])
        columns = {"next_due": due}
        if why:
            columns["last_result"] = why
        return columns

    async def change_rule(self, account_id, rule, columns, drop, reschedule):
        """Stores an edit of a rule, under the dongle's lock: the rule, the removal of what it had waiting (drop) and
        its next time are one transaction, so no stop of the server leaves a disabled rule's actions behind. rule is
        the rule as it will be."""
        ref = rule["ref"]
        await self._reschedule(account_id, ref)         # a mark left over must not undo this edit later
        if reschedule:
            columns.update(await self._next_columns(account_id, rule))
        lost, clean = await self.giving_up(account_id, ref, rule["id"]) if drop else (False, False)
        async with self.db.transaction() as tx:
            await data.update_automation(tx, account_id, rule["id"], **columns)
            if drop:
                await data.delete_pending_of_rule(tx, account_id, ref, rule["id"])
            note = await self._not_put_back(tx, account_id, ref, f"{rule['id']}:{lost}",
                                            "its rule was changed or switched off") if lost else None
        if clean:
            self._clean_gone(ref)
        self._deliver(note)
        self.wake.set()

    async def delete_rule(self, account_id, ref, rule_id):
        """Removes a rule with what it had waiting, under the dongle's lock. False where there is none."""
        lost, clean = await self.giving_up(account_id, ref, rule_id)
        async with self.db.transaction() as tx:
            if not await data.delete_automation(tx, account_id, ref, rule_id):
                return False
            note = await self._not_put_back(tx, account_id, ref, f"{rule_id}:{lost}",
                                            "its rule was removed") if lost else None
        if clean:
            self._clean_gone(ref)
        self._deliver(note)
        return True

    async def _schedule_unscheduled(self):
        today = int(self.clock() // 86400)
        for rule in await data.unscheduled_rules(self.db):
            if rule["trigger"]["type"] not in ("time", "sun") or self._tried.get(rule["id"]) == today:
                continue
            due, why = await self.next_time(rule["account_id"], rule, int(self.clock()), rule["last_date"])
            if due is None:
                self._tried[rule["id"]] = today         # none to be found: asked again tomorrow
            else:
                self._tried.pop(rule["id"], None)
            await data.update_automation(self.db, rule["account_id"], rule["id"], next_due=due,
                                         **({"last_result": why} if why else {}))

    async def zone_changes(self, account_id, ref, change):
        """Runs change(db) (which stores a new zone or place) for one dongle (ref) or the account (None), and computes
        the clock and sun rules concerned again: their waiting settings are cleared. Where the zone moved east, the
        times the move skipped count as downtime. The rules are marked in the transaction that stores the zone, so a
        stop of the server at any point leaves the work to be done before anything of the dongle is fired or sent.
        A change of one dongle's own settings (the filter's too) is stored under that dongle's lock."""
        async with locks.account(account_id), (locks.dongle(ref) if ref else contextlib.nullcontext()):
            refs = [ref] if ref else [d.ref for d in await data.dongles(self.db, account_id)]
            before = {r: (await self.zone(account_id, r)) for r in refs}
            now = int(self.clock())
            async with self.db.transaction() as tx:
                await change(tx)
                for one in refs:
                    old, new = before[one], await self.zone(account_id, one, tx)
                    if (old[1], old[2]) == (new[1], new[2]):
                        continue
                    skipped = 0
                    if old[0] and new[0]:
                        skipped = max(0, int((timing.local(now, new[0]).utcoffset()
                                              - timing.local(now, old[0]).utcoffset()).total_seconds()))
                    for rule in await data.automations(tx, account_id, one):
                        if rule["trigger"]["type"] in ("time", "sun"):
                            await data.mark_reschedule(tx, account_id, rule["id"], now - skipped)
        for one in refs:
            async with locks.dongle(one):
                await self._reschedule(account_id, one)
        await self.refresh()

    async def _reschedule_marked(self):
        for ref, account_id in (await data.marked_dongles(self.db)).items():
            async with locks.dongle(ref):
                await self._reschedule(account_id, ref)

    async def _reschedule(self, account_id, ref):
        """Under the dongle's lock: each rule a zone or place change marked loses what it had waiting and gets its new
        next time; the mark goes in the same transaction. A change stored while one was computed with has raised the
        mark's revision: nothing is written for the older one, and the rule is done again."""
        while marked := await data.marked_rules(self.db, account_id, ref):
            for rule in marked:
                columns = await self._next_columns(account_id, rule, rule["recompute_from"])
                lost, clean = await self.giving_up(account_id, ref, rule["id"])
                async with self.db.transaction() as tx:
                    if not await data.update_automation(tx, account_id, rule["id"], revision=rule["recompute_rev"],
                                                        recompute_from=None, **columns):
                        continue
                    await data.delete_pending_of_rule(tx, account_id, ref, rule["id"])
                    note = await self._not_put_back(tx, account_id, ref, f"{rule['id']}:{lost}",
                                                    "your time zone or place changed") if lost else None
                if clean:
                    self._clean_gone(ref)
                self._deliver(note)
                self._tried.pop(rule["id"], None)
                self.wake.set()

    # ---------------------------------------------------------------- firing
    async def _fire_due(self):
        now = int(self.clock())
        found = []
        for rule in await data.due_rules(self.db, now):
            trigger = rule["trigger"]
            tz, _, place = await self.zone(rule["account_id"], rule["ref"])
            latest = None
            if tz and trigger["type"] == "time":
                latest = timing.last_clock(trigger["at"], trigger["days"], tz, rule["next_due"], now,
                                           rule["last_date"])
            elif tz and place and trigger["type"] == "sun":
                latest = timing.last_sun(trigger["event"], trigger["offset_min"], trigger["days"], tz, place,
                                         rule["next_due"], now, rule["last_date"])
            if latest is None:
                await self.schedule(rule["account_id"], rule)
            else:
                found.append((latest[0], rule["position"], rule["id"], latest[1], rule))
        # Missed firings of several rules go in the order they were due.
        for due, _, rule_id, date, seen in sorted(found, key=lambda f: f[:3]):
            async with locks.dongle(seen["ref"]):
                await self._reschedule(seen["account_id"], seen["ref"])
                rule = await data.automation(self.db, seen["account_id"], seen["ref"], rule_id)
                if rule and rule["enabled"] and rule["next_due"] == seen["next_due"]:
                    await self.fire(rule, due, date)

    async def fire(self, rule, due, date=None, event=None):
        """One firing of a rule, under the dongle's lock. date is the local date of a clock or sun firing. event: the
        stored event this firing consumes, noted on the rule with what the firing writes."""
        account_id, ref, now = rule["account_id"], rule["ref"], int(self.clock())
        await self._recover(account_id, ref)
        columns = {} if event is None else {"filter_event": event}
        if date is not None:
            next_due, why = await self.next_time(account_id, rule, max(now, due), date)
            columns = {"next_due": next_due, "last_date": date}
        account = await data.time_settings(self.db, account_id)
        if account["disabled"] or account["deleting"]:
            columns.pop("last_date", None)
            if columns:
                await data.update_automation(self.db, account_id, rule["id"], **columns)
            return
        result, condition = "", rule["only_if"]["power"]
        start, end = rule["only_if"]["from"], rule["only_if"]["to"]
        if start is not None:
            tz = (await self.zone(account_id, ref))[0]
            if tz is None or not timing.in_window(due, start, end, tz):
                result = "skipped: outside its time window"
        row = await data.dongle_any_state(self.db, account_id, ref)
        reachable = row is not None and self.reachable(row)
        if not result and condition:
            known = await self._power_before(account_id, ref, due, self._seen[ref] if reachable else None)
            if known is not None:
                if known != condition:
                    result = f"skipped: the unit is not {condition}"
                condition = None
        written, note = [], None
        async with self.db.transaction() as tx:
            # A filter reminder that is gone meanwhile fires nothing.
            if event is not None and await data.held_filter_event(tx, account_id, ref) != event:
                return
            if not result:
                written = await self._queue(tx, rule, due, condition)
                columns["last_fired"] = now
                result = "waiting to be sent" if written else "ran"
            await data.update_automation(tx, account_id, rule["id"], last_result=result, **columns)
            # The notice is stored with the firing, and delivered from there.
            if not result.startswith("skipped") and rule["notify"]["on"]:
                text = rule["notify"].get("text") or rule["name"]
                if rule["actions"] and not reachable:
                    text = f"{text[:200 - len(NOT_CONNECTED) - 2]}: {NOT_CONNECTED}"
                note = await data.add_outbox(tx, account_id, ref, f"rule:{rule['id']}:{due}", text,
                                             rule["notify"].get("channels"), now)
        if written:
            self._pending[ref] = account_id
            self.wake.set()
        if note:
            self.notify.entry(note)

    async def _power_before(self, account_id, ref, due, seen):
        """"on" or "off" as the unit will be when the setting due at `due` is sent: from earlier waiting settings, else
        from the report of a reachable dongle; None where neither says."""
        earlier = [p for p in await data.pending(self.db, account_id, ref)
                   if p["field"] in ("power", "mode", "self_clean") and p["due"] < due]
        if earlier:
            last = max(earlier, key=lambda p: (p["due"], p["field"] == "power"))
            if last["field"] == "self_clean" and last["before_state"]:     # the unit is put back as it was
                off = json.loads(last["before_state"]).get("power") is False
            else:
                off = last["field"] == "self_clean" or (last["field"] == "power"
                                                        and json.loads(last["value"]) is False)
            return "off" if off else "on"
        if seen is None:
            return None
        mode = seen.state.get("mode")
        return None if not isinstance(mode, str) else "off" if mode == "off" else "on"

    async def _queue(self, tx, rule, due, only_power):
        """Writes a rule's settings as the values that wait, each only where it is newer than what waits already. The
        same moment: off wins over on, else the rule higher in the list. Returns the fields written."""
        account_id, ref, actions, position = rule["account_id"], rule["ref"], rule["actions"], rule["position"]
        rows = {p["field"]: p for p in await data.pending(tx, account_id, ref)}
        written = []

        def is_off(row):
            return row["field"] == "self_clean" or (row["field"] == "power" and json.loads(row["value"]) is False)

        def newer(off, row):
            return (due, off, -position) >= (row["due"], is_off(row), -row["position"])

        async def put(field):
            await data.put_pending(tx, account_id, ref, field, json.dumps(actions[field]), rule["id"], due, position,
                                   only_power)
            written.append(field)
            self._unconfirmed.pop((ref, field), None)
            self._sent_on.pop((ref, field), None)

        async def replace(off, others):
            """Removes the older waiting settings this power value replaces; False where one of them is newer."""
            found = [rows[f] for f in others if f in rows]
            if not all(newer(off, row) for row in found):
                return False
            for row in found:
                await data.delete_pending(tx, account_id, ref, row["field"], due=row["due"])
                del rows[row["field"]]
            return True

        if actions.get("power") is False:
            if await replace(True, ("power", "mode")):
                await put("power")
                # Nothing is put back on a unit that is to be off.
                for row in [r for r in rows.values() if r["step"] == "restore" and r["due"] <= due]:
                    await data.delete_pending(tx, account_id, ref, row["field"], due=row["due"])
                    del rows[row["field"]]
        elif actions.get("self_clean"):
            # A power or mode still to be put back after an earlier clean stays: it says how the unit was.
            on = [f for f in ("power", "mode") if f in rows and not is_off(rows[f]) and rows[f]["step"] != "restore"]
            if await replace(True, on) and ("self_clean" not in rows or newer(True, rows["self_clean"])):
                before = rows["self_clean"]["before_state"] if "self_clean" in rows else None
                await put("self_clean")
                if before:          # the unit may be switched already: how it was before stays known
                    await data.update_pending(tx, account_id, ref, "self_clean", due, before_state=before)
        elif actions.get("power") is True or "mode" in actions:
            offs = [f for f in ("power",) if f in rows and is_off(rows[f])]
            # A clean that has not been started yet gives way; one the unit runs is waited for.
            if "self_clean" in rows and rows["self_clean"]["step"] in (None, "off", "settle", "on"):
                offs.append("self_clean")
            if await replace(False, offs):
                for field in ("power", "mode"):
                    if field in actions and (field not in rows or newer(False, rows[field])):
                        await put(field)
        for field in HELD_WHILE_OFF:
            if field in actions and (field not in rows or newer(False, rows[field])):
                await put(field)
        return written

    async def run_now(self, account_id, rule):
        """A person's "run now", under the dongle's lock, with the rule as read under it: the actions are queued as due
        this moment, without the rule's conditions. Returns "sending" or "waiting"."""
        await self._recover(account_id, rule["ref"])
        async with self.db.transaction() as tx:
            written = await self._queue(tx, rule, int(self.clock()), None)
            await data.update_automation(tx, account_id, rule["id"], last_fired=int(self.clock()),
                                         last_result="waiting to be sent" if written else "ran")
        row = await data.dongle(self.db, account_id, rule["ref"])
        if written:
            self._pending[rule["ref"]] = account_id
            self._backoff.pop(rule["ref"], None)
            self.wake.set()
        return "sending" if row and self.reachable(row) else "waiting"

    async def command(self, account_id, ref, fields):
        """A person's command, (status, body). It is published, answered and taken note of under the dongle's lock, as
        a flush is: no setting chosen before it is published after it. What it was and what waited then is stored
        before it leaves, so that a stop of the server cannot let an older setting follow it. Without an answer it may
        have been carried out, and counts as taken."""
        async with locks.dongle(ref):
            await self._recover(account_id, ref)
            rows = await data.pending(self.db, account_id, ref)
            # Only a message that can be sent is recorded as under way (the reference is 16 hex characters).
            noted = bool(rows) and self.commands.wire("0" * 16, fields)[1] is None
            if noted:
                intent = {"fields": fields, "rows": [[p["field"], p["due"]] for p in rows]}
                # In ASCII: any string of a request can be stored, and one that cannot be sent is refused below.
                text = json.dumps(intent, separators=(",", ":"))
                await data.set_dongle_settings(self.db, account_id, ref, manual=text)
            status, body = await self.commands.send(account_id, ref, fields)
            if status in (200, 504):
                # What a person set replaces what a rule still had waiting for the same settings.
                self._commanded[ref] = self.monotonic()
                await self._accepted(account_id, ref, fields)
            elif noted:
                await data.set_dongle_settings(self.db, account_id, ref, manual=None)
        return status, body

    async def _recover(self, account_id, ref):
        """Under the dongle's lock, before anything of it is queued or sent: rules marked by a zone or place change are
        computed again, and a person's command that a stop of the server left unsettled counts as taken, for the
        settings that waited when it left."""
        await self._reschedule(account_id, ref)
        text = (await data.dongle_settings(self.db, account_id, ref))["manual"]
        if text:
            intent = json.loads(text)
            self._commanded[ref] = self.monotonic()
            await self._accepted(account_id, ref, intent["fields"], {tuple(r) for r in intent["rows"]})

    async def accepted(self, account_id, ref, fields):
        """A person's command was taken: older waiting values of the settings it set are no longer wanted, and a
        clean of a rule does not put them back. A power off leaves nothing to put back."""
        self._commanded[ref] = self.monotonic()
        # Under the dongle's lock: a clean that ends at this moment has queued its values or has not read its row yet.
        async with locks.dongle(ref):
            await self._accepted(account_id, ref, fields)

    async def _accepted(self, account_id, ref, fields, only=None):
        """What a command changes of the waiting settings, all in one transaction with the removal of the stored
        command. only: {(field, due)}, the settings it may change."""
        names = set()
        for key, value in fields.items():
            if key in ("power", "mode"):
                names.add("power")
                if key == "mode" or switch_value(value) is False:
                    names.add("mode")
            elif key in ("target", "temperature", "setpoint"):
                names.add("target")
            elif key in ("clean", "clean_start") and switch_value(value) is True:
                names.add("self_clean")
            else:
                names.add(key)
        off = switch_value(fields.get("power", True)) is False or fields.get("mode") == "off"
        rows = await data.pending(self.db, account_id, ref)
        if only is not None:
            rows = [p for p in rows if (p["field"], p["due"]) in only]
        row = await data.dongle_any_state(self.db, account_id, ref)
        caps = await self.capabilities(account_id, row) if row else None
        async with self.db.transaction() as tx:
            if "power" in names:
                rows = await self._end_unstarted_clean(tx, account_id, ref, rows, off, caps)
            for p in rows:
                if off and p["step"] == "restore":
                    names.add(p["field"])
                if p["field"] == "self_clean" and p["before_state"]:
                    before = json.loads(p["before_state"])
                    kept = None if off else json.dumps({k: v for k, v in before.items() if k not in names})
                    await data.update_pending(tx, account_id, ref, "self_clean", p["due"], before_state=kept)
            for p in rows:
                if p["field"] in names and p["due"] <= int(self.clock()):
                    await data.delete_pending(tx, account_id, ref, p["field"], due=p["due"])
            await data.set_dongle_settings(tx, account_id, ref, manual=None)
        if "self_clean" in names:
            self._cleaning.pop(ref, None)
            self._end_fan(ref, "the clean was removed")

    async def _end_unstarted_clean(self, tx, account_id, ref, rows, off, caps):
        """A person switched the unit: a clean whose start has not left would reverse that, so it ends. An off agrees
        with the clean of a unit that takes its start while off (all but Midea). Returns the rows that stay."""
        clean = next((p for p in rows if p["field"] == "self_clean" and p["step"] in UNSTARTED), None)
        if clean is None:
            return rows
        if off and caps and caps.get("protocol") != "Midea":
            return rows
        await data.delete_pending(tx, account_id, ref, "self_clean", due=clean["due"])
        await data.update_automation(tx, account_id, clean["automation_id"],
                                     last_result="self clean cancelled: the unit was switched by hand")
        self._cleaning.pop(ref, None)
        log.info("self clean of %s: step %s ended: switched by hand", ref, clean["step"])
        return [p for p in rows if p is not clean]

    async def giving_up(self, account_id, ref, rule_id):
        """Before a rule's waiting settings are removed, under the dongle's lock: (lost, clean). lost: the unit is then
        not put back as it was before a clean; it is the time the lost settings were due, which names the occurrence,
        else None. clean: a clean's row is among them. The caller stores the notice with the removal, and ends the
        clean's observation once they are removed."""
        rows = [p for p in await data.pending(self.db, account_id, ref) if p["automation_id"] == rule_id]
        lost = [p["due"] for p in rows if p["field"] == "self_clean" and p["before_state"]
                or p["step"] == "restore" and self._differs(ref, p)]
        return max(lost, default=None), any(p["field"] == "self_clean" for p in rows)

    def _differs(self, ref, p):
        seen = self._seen.get(ref)
        return seen is None or not self._shows(seen.state, p, None)

    # ---------------------------------------------------------------- notices
    async def _store_notice(self, db, account_id, ref, event, text):
        """Stores a notice of the account's switches, once an occurrence (event). db: the transaction of the change
        it tells of. Returns the entry for _deliver(), which is called once the change is committed; where that is not
        reached, or the delivery fails, the engine's passes take the entry up."""
        return await data.add_outbox(db, account_id, ref, event, text, None, int(self.clock()))

    def _deliver(self, note):
        if note:
            self.notify.entry(note)

    async def _load_pauses(self):
        """After a server start: the pauses and their notices the database holds. A pause keeps its end."""
        for row in await data.paused_dongles(self.db):
            ref, until = row["ref"], row["paused_until"]
            if ref not in self._paused:
                # Never more than the pause's own length, should the clock have gone back.
                left = min(max(until - self.clock(), 0), self.hour.seconds)
                self._paused[ref], self._paused_wall[ref] = self.monotonic() + left, until
        for row in await data.pause_notices(self.db):
            self._pause_notice.setdefault((row["ref"], row["event"]), (row["account_id"], row["text"]))
        self._pauses_loaded = True

    async def _store_pauses(self):
        """The pauses and their notices that could not be stored yet."""
        for ref in dict.fromkeys(ref for ref, _ in [*self._pause_unsaved, *self._pause_notice]):
            await self._store_pause(ref)

    async def _store_pause(self, ref):
        """Stores the dongle's pauses, each end with its notice, then moves the notices to the outbox. What fails stays
        waiting, and nothing else of a pass is held up."""
        # The flush that trips the limit and a pass may both come here: a write that ends after the notice has
        # moved to the outbox would keep it again, and a restart would tell it again.
        async with self._pause_writes:
            try:
                unsaved = {key: value for key, value in self._pause_unsaved.items() if key[0] == ref}
                if unsaved:
                    account_id = next(iter(unsaved.values()))[0]
                    async with self.db.transaction() as tx:
                        await data.set_dongle_settings(tx, account_id, ref,
                                                       paused_until=max(until for _, until, _ in unsaved.values()))
                        for (_, event), (_, _, text) in unsaved.items():
                            await data.add_pause_notice(tx, account_id, ref, event, text)
                    for key, (account_id, _, text) in unsaved.items():
                        self._pause_unsaved.pop(key, None)
                        self._pause_notice[key] = (account_id, text)
                for key, (account_id, text) in [(k, v) for k, v in self._pause_notice.items() if k[0] == ref]:
                    note = None
                    async with self.db.transaction() as tx:
                        if await data.take_pause_notice(tx, account_id, ref, key[1]):
                            note = await self._store_notice(tx, account_id, ref, key[1], text)
                    self._pause_notice.pop(key, None)
                    self._deliver(note)
            except Unavailable as error:
                log.warning("the pause of a dongle is not recorded yet: %s", error.__class__.__name__)

    async def _end_pauses(self):
        """Forgets the pauses that are over, on the dongle's row too."""
        for ref, end in list(self._paused.items()):
            if self.monotonic() < end or any(key[0] == ref for key in self._pause_unsaved):
                continue
            try:
                await data.end_pause(self.db, ref, self._paused_wall.get(ref))
            except Unavailable as error:
                log.warning("the end of a dongle's pause is not stored yet: %s", error.__class__.__name__)
                continue
            if self._paused.get(ref) == end:
                del self._paused[ref]
                self._paused_wall.pop(ref, None)

    async def _not_put_back(self, db, account_id, ref, occurrence, why):
        return await self._store_notice(db, account_id, ref, f"back:{occurrence}",
                                        f"Self clean: the unit was not put back as it was, {why}.")

    async def cancel(self, account_id, ref, field):
        """A person cancels one waiting setting. False where none waits."""
        async with locks.dongle(ref):
            row = next((p for p in await data.pending(self.db, account_id, ref) if p["field"] == field), None)
            if row is None:
                return False
            why = None
            if field == "self_clean":
                if row["before_state"]:
                    why = "the clean was cancelled"
            elif row["step"] == "restore" and self._differs(ref, row):
                why = f"{field} was cancelled"
            async with self.db.transaction() as tx:
                if not await data.delete_pending(tx, account_id, ref, field):
                    return False
                note = await self._not_put_back(tx, account_id, ref, f"{row['automation_id']}:{row['due']}:{field}",
                                                why) if why else None
            if field == "self_clean":
                self._cleaning.pop(ref, None)
                self._end_fan(ref, "the clean was removed")
            self._deliver(note)
            return True

    # ---------------------------------------------------------------- rules that a state fires
    async def _events_now(self):
        rules_of = {}
        while self._events:
            ref, account_id, kind, value, connection, at = self._events.popleft()
            if ref not in rules_of:
                rules_of[ref] = [r["id"] for r in await data.automations(self.db, account_id, ref)
                                 if r["enabled"] and r["trigger"]["type"] in ("room", "clean")]
            for rule_id in rules_of[ref]:
                async with locks.dongle(ref):
                    rule = await data.automation(self.db, account_id, ref, rule_id)
                    if not rule or not rule["enabled"]:
                        continue
                    if kind == "clean" and rule["trigger"] == {"type": "clean", "event": value}:
                        await self.fire(rule, int(self.clock()))
                    elif kind == "room" and rule["trigger"]["type"] == "room":
                        await self._room(rule, value, connection, at)

    async def _room(self, rule, room, connection, at):
        """Fires once on crossing the level: two states of one connection, 45 s apart, beyond it; armed again only
        after the room was 1.0 degree back (a new or re-enabled rule: back on the other side)."""
        trigger, account_id = rule["trigger"], rule["account_id"]
        below = trigger["op"] == "below"
        level = trigger["value"]
        beyond = room < level if below else room > level
        if not rule["armed"]:
            back = not beyond if rule["armed"] is None else \
                (room >= level + HYSTERESIS if below else room <= level - HYSTERESIS)
            if back:
                await data.update_automation(self.db, account_id, rule["id"], armed=True)
            self._samples.pop(rule["id"], None)
            return
        if not beyond:
            self._samples.pop(rule["id"], None)
            return
        first = self._samples.get(rule["id"])
        if first is None or first[0] != connection:
            self._samples[rule["id"]] = (connection, at)
            return
        now = int(self.clock())
        if at - first[1] < ROOM_APART or (rule["last_fired"] and now - rule["last_fired"] < ROOM_AGAIN):
            return
        del self._samples[rule["id"]]
        await data.update_automation(self.db, account_id, rule["id"], armed=False)
        if len(trigger["days"]) < 7:
            tz = (await self.zone(account_id, rule["ref"]))[0]
            if tz is None or timing.weekday(timing.local(now, tz).date()) not in trigger["days"]:
                await data.update_automation(self.db, account_id, rule["id"], last_result="skipped: not on this day")
                return
        await self.fire(rule, now)

    # ---------------------------------------------------------------- run hours and the filter
    async def save_run_hours(self, fire=True):
        self._run_saved = self.monotonic()
        for ref in list(self._run):
            async with locks.run_hours(ref):            # not while the count is being started again
                seconds = int(self._run.get(ref, 0))
                account_id = self._owner.get(ref)
                if seconds < 1 or account_id is None:
                    continue
                # The count and the reminder it makes due are stored together.
                async with self.db.transaction() as tx:
                    await data.add_run_seconds(tx, account_id, ref, seconds)
                    await data.mark_filter_due(tx, account_id, ref, int(self.clock()))
                self._run[ref] -= seconds
        if fire:
            await self._filter_events()

    async def _filter(self, account_id, ref):
        await data.mark_filter_due(self.db, account_id, ref, int(self.clock()))
        await self._filter_event(account_id, ref)

    async def _filter_events(self):
        for ref, account_id in (await data.filter_events(self.db)).items():
            await self._filter_event(account_id, ref)

    async def _filter_event(self, account_id, ref):
        """Consumes the stored filter reminder of a dongle. Each filter rule notes the event with what its firing writes,
        so a pass cut by a failure is finished by the next one and no rule fires twice. Under the dongle's lock, as a
        reset and a change of the filter settings are."""
        async with locks.dongle(ref):
            held = await data.dongle_settings(self.db, account_id, ref)
            event = held["filter_event"]
            if event is None:
                return
            told = False
            for found in await data.automations(self.db, account_id, ref):
                if found["enabled"] and found["trigger"]["type"] == "filter":
                    rule = await data.automation(self.db, account_id, ref, found["id"])
                    if not rule or not rule["enabled"] or rule["trigger"]["type"] != "filter":
                        continue
                    if rule["filter_event"] != event:
                        await self.fire(rule, event, event=event)
                    told = told or rule["notify"]["on"]
            note = None
            async with self.db.transaction() as tx:
                if await data.end_filter_event(tx, account_id, ref, event) and not told:
                    note = await data.add_outbox(tx, account_id, ref, f"filter:{event}",
                                                 f"The filter has run {held['filter_hours']} hours: clean it.", None,
                                                 int(self.clock()))
            if note:
                self.notify.entry(note)

    async def _send_outbox(self):
        """The stored notices that are not delivered: after a failure or a stop they are taken up here."""
        for note in await data.outbox(self.db):
            self.notify.entry(note)

    # ---------------------------------------------------------------- flushing
    def reachable(self, row):
        seen = self._seen.get(row.ref)
        return (seen is not None and seen.connection == self._connection.get(row.ref, 0)
                and self.monotonic() - seen.at < STATE_LIFE and self.store.online(row) and row.state == "linked"
                and not row.blocked(self.clock()) and seen.state.get("valid") is True
                and seen.state.get("link") is True)

    def _look_again(self, ref, seconds):
        self._deadline[ref] = self.monotonic() + seconds

    async def _watch(self, row):
        try:
            await self.store.watch(row)
        except BrokerError:
            pass                    # the command's own answer tells that the broker is away

    async def _drop(self, account_id, ref, row, why, tell=False):
        """Removes one waiting setting and records why on its rule."""
        note = None
        async with self.db.transaction() as tx:
            await data.delete_pending(tx, account_id, ref, row["field"], due=row["due"])
            await data.update_automation(tx, account_id, row["automation_id"], last_result=why)
            if tell:
                note = await self._store_notice(
                    tx, account_id, ref, f"drop:{row['automation_id']}:{row['due']}:{row['field']}",
                    f"An automation's setting ({row['field']}) was not applied: {why}")
        self._unconfirmed.pop((ref, row["field"]), None)
        self._deliver(note)

    async def _flush(self, account_id, ref):
        self._deadline.pop(ref, None)
        await self._recover(account_id, ref)
        rows = await data.pending(self.db, account_id, ref)
        if not rows:
            self._pending.pop(ref, None)
            self._cleaning.pop(ref, None)
            return
        row = await data.dongle_any_state(self.db, account_id, ref)
        account = await data.time_settings(self.db, account_id)
        if not row or not self.reachable(row) or account["disabled"] or account["deleting"]:
            self._unsettle(ref)                                   # time away uses up no resend
            return
        seen, now = self._seen[ref], self.monotonic()   # this one report is judged by, whatever arrives meanwhile
        state = seen.state
        caps = await self.capabilities(account_id, row)
        rows = await self._confirm(account_id, ref, rows, seen, caps)
        clean = next((p for p in rows if p["field"] == "self_clean"), None)
        under_way = clean is not None and clean["step"] is not None
        if clean is None or clean["step"] not in ("sending", "start", "running"):
            self._cleaning.pop(ref, None)
        if not under_way:
            # A flag holds for as long as a clean may take, counted from when it was first seen, and no longer.
            if self._flag.get(ref) and ref not in self._ignore_clean:
                left = self._flag_since.get(ref, 0) + clean_longest(caps) - self.clock()
                if left > 0:
                    self._look_again(ref, left)
                    return
                self._ignore_clean.add(ref)
                self._clean_seen[ref] = 0
                self._clean_unsaved[ref] = account_id
            if ref not in self._clean_seen:             # the first flush of this run: what the last one saw
                held = await data.dongle_settings(self.db, account_id, ref)
                self._clean_seen.setdefault(ref, held["clean_seen"] or 0)
            left = self._clean_seen[ref] + clean_hold(caps) - self.clock()
            if left > 0:
                self._look_again(ref, left)
                return
        before = self._backoff.get(ref)
        if before and now < before[0]:
            self._look_again(ref, before[0] - now)
            return
        if caps is None or not rows:
            return                  # the dongle has not said what it can do: everything waits
        if clean is not None:
            if await self._clean(account_id, ref, row, clean, rows, seen, caps):
                await self._flush(account_id, ref)      # what is to be put back is queued: judged at once
            return
        await self._settings(account_id, ref, row, rows, seen, caps)

    async def _judged(self, account_id, ref, rows, firings):
        """A firing's power condition is judged once: its settings that still wait lose it."""
        for p in rows:
            if p["only_power"] and (p["automation_id"], p["due"]) in firings:
                await data.update_pending(self.db, account_id, ref, p["field"], p["due"], only_power=None)
                p["only_power"] = None

    async def _confirm(self, account_id, ref, rows, seen, caps):
        """Removes the settings a report confirms, and returns the rest; one unconfirmed for long is sent again. A
        report that was there before the value was sent confirms nothing."""
        state, left = seen.state, []
        for p in rows:
            if not p["sends"] or p["field"] == "self_clean":
                left.append(p)
                continue
            key = (ref, p["field"])
            errors = state.get("error_keys") if isinstance(state.get("error_keys"), list) else []
            names = {p["field"]} | ({"power", "mode"} if p["field"] in ("power", "mode") else set())
            done = state.get("cmd_seq")
            numbers = state.get("error_seq") if isinstance(state.get("error_seq"), dict) else {}
            ours = p["sent_seq"] is not None and self._sent_on.get(key) == seen.connection
            if ours and any(numbers.get(name) == p["sent_seq"] for name in names):
                # This very command failed, whatever has been commanded since: its number confirms nothing any more.
                await data.update_pending(self.db, account_id, ref, p["field"], p["due"], sent_seq=None)
                p["sent_seq"], ours = None, False
            # Finished: the dongle's window of 256 numbers (docs/api.md, "cmd_seq").
            reached = ours and type(done) is int and ((done - p["sent_seq"]) & 0xFFFF) < 256
            later = seen.ingress > self._sent_after.get(key, 0)
            if later and self._shows(state, p, caps) or (reached and not names & set(errors)):
                await data.delete_pending(self.db, account_id, ref, p["field"], due=p["due"])
                if p["step"] != "restore":
                    await data.update_automation(self.db, account_id, p["automation_id"], last_result="done")
                self._unconfirmed.pop(key, None)
                continue
            since = self._unconfirmed.setdefault(key, self.monotonic())
            if self.monotonic() - since >= CONFIRM_WAIT:
                self._unconfirmed.pop(key, None)
                if p["sends"] >= SENDS:
                    await self._drop(account_id, ref, p, "not confirmed by the unit", tell=True)
                    continue
                p = dict(p, again=True)
            else:
                self._look_again(ref, CONFIRM_WAIT - (self.monotonic() - since))
            left.append(p)
        return left

    def _shows(self, state, p, caps):
        """Whether the state already has the value."""
        value, field, mode = json.loads(p["value"]), p["field"], state.get("mode")
        if field == "power":
            return isinstance(mode, str) and (mode != "off") == value
        if field == "mode":
            return mode == value
        if field == "target":
            step = ((caps or {}).get("target") or {}).get("step") or 0.5
            return number(state.get("target")) and round(state["target"] / step) == round(value / step)
        if field in ("fan", "swing"):
            return state.get(field) == value
        extras = state.get("extras")
        if not isinstance(extras, dict) or field not in extras:
            return False
        have = extras[field]
        if type(have) is int and type(value) is str:       # a choice: read as a number, set by its text
            have = str(have)
        return type(have) is type(value) and have == value

    async def _settings(self, account_id, ref, row, rows, seen, caps):
        state, now = seen.state, self.monotonic()
        waiting = [p for p in rows if not p["sends"] or p.get("again")]
        # A condition on the power that could not be judged when the rule fired.
        power = "off" if state.get("mode") == "off" else "on"
        failed = {(p["automation_id"], p["due"]) for p in waiting if p["only_power"] and p["only_power"] != power}
        for p in [p for p in waiting if (p["automation_id"], p["due"]) in failed]:
            await self._drop(account_id, ref, p, f"skipped: the unit is not {p['only_power']}")
        waiting = [p for p in waiting if (p["automation_id"], p["due"]) not in failed]
        rows = [p for p in rows if (p["automation_id"], p["due"]) not in failed]
        await self._judged(account_id, ref, rows,
                           {(p["automation_id"], p["due"]) for p in waiting if p["only_power"]})
        values = {p["field"]: json.loads(p["value"]) for p in rows}
        mode_after = values.get("mode") or (state.get("mode") if state.get("mode") != "off" else None)
        fitting = []
        for p in waiting:
            problem = autorules.field_problem(p["field"], values[p["field"]], caps, mode_after)
            if problem and p["step"] == "restore":
                # The mode it is to be in takes no such setting (a newer value chose it): nothing to put back.
                await data.delete_pending(self.db, account_id, ref, p["field"], due=p["due"])
            elif problem:
                await self._drop(account_id, ref, p, f"left out: {problem}", tell=True)
            else:
                fitting.append(p)
        # While the unit is off, or an off is waiting, the other settings wait for the next "on".
        if values.get("power") is False:
            will_be_on = False
        else:
            will_be_on = values.get("power") is True or "mode" in values or state.get("mode") != "off"
        sendable = [p for p in fitting if will_be_on or p["field"] not in HELD_WHILE_OFF]
        # A value the unit has already is not sent, but only on a state that is sure to be present.
        matching = [p for p in sendable if self._shows(state, p, caps)]
        unsure = []
        if matching:
            if self._seen.get(ref) is not seen:             # a newer report came: decided again with that one
                self._again.add(ref)
                return
            asked = self._asked.get(ref)
            if asked is not None and now - asked > ASKED_LIFE:
                asked = None
            fresh = now - seen.at <= STATE_FRESH if asked is None else seen.at > asked
            if not fresh:
                if asked is None:
                    asked = self._asked[ref] = now
                    await self._watch(row)
                if now - asked < STATE_FRESH:
                    self._look_again(ref, STATE_FRESH - (now - asked))
                    return
                # No newer state came: sent as it is, which changes nothing where the unit still has the value.
                unsure, matching = matching, []
            for p in matching:
                await data.delete_pending(self.db, account_id, ref, p["field"], due=p["due"])
                if p["step"] != "restore":
                    await data.update_automation(self.db, account_id, p["automation_id"],
                                                 last_result="the unit was set so already")
                self._unconfirmed.pop((ref, p["field"]), None)
            sendable = [p for p in sendable if p not in matching]
        self._asked.pop(ref, None)
        # Switching on and off is spaced out, for the compressor.
        off_now = state.get("mode") == "off"
        # A value sent on an old state may switch the unit too.
        switching = [p for p in sendable if p["field"] == "power" and values["power"] == off_now
                     or p["field"] == "mode" and off_now or p["field"] in ("power", "mode") and p in unsure]
        gap = await self._gap_left(account_id, ref) if switching else 0
        # Owner, 2027-01-01: what a clean that ran is put back with does not wait, as the unit may soon cut the
        # dongle's power. The whole command goes: a rule's newer value may be what switches. The change is still
        # stored, so the next one waits.
        if switching and any(p["step"] == "restore" and p["observed_at"] is not None for p in sendable):
            gap = 0
        if switching and gap > 0:
            held = {p["field"] for p in switching}
            if off_now:
                held |= {"power", "mode", *HELD_WHILE_OFF}
            sendable = [p for p in sendable if p["field"] not in held]
            self._look_again(ref, gap)
        if not sendable:
            return
        fields = {p["field"]: values[p["field"]] for p in sendable}
        switches = bool(switching) and gap <= 0
        status, body = await self._command(account_id, ref, fields, switches=switches)
        if status is None:
            return
        if status == 200:
            await self._taken(account_id, ref, row, sendable, body)
        elif status in (400, 413):
            await self._split(account_id, ref, row, sendable, values, body, switches)
        elif value_refused(status, body) and any(p["step"] == "restore" for p in sendable):
            await self._apart(account_id, ref, row, sendable, values, body, switches, off_now)
        else:
            applied = self._applied(body)
            done = [p for p in sendable if p["field"] in applied or ("state" in applied and p["field"] in CLIMATE)]
            await self._mark(account_id, ref, done, None)
            self._refused_for_now(ref, status, body)

    async def _gap_left(self, account_id, ref):
        """The seconds until an automation may switch this unit on or off again. Where it is not known when it was
        last switched (a command the server did not see the end of, or a release that did not store it), the full time
        counts from the start of this run."""
        if ref not in self._power_at:
            at = (await data.dongle_settings(self.db, account_id, ref))["switched_at"]
            if at == SWITCH_UNKNOWN:
                self._power_at[ref] = self._started
                await data.set_dongle_settings(self.db, account_id, ref, switched_at=math.ceil(
                    self.clock() - (self.monotonic() - self._started)))
            else:
                self._power_at[ref] = -1e18 if at is None else self.monotonic() - max(0, self.clock() - at)
        return self._power_at[ref] + limits.number("power_change_gap") - self.monotonic()

    async def _command(self, account_id, ref, fields, follow=False, switches=False):
        """(status, body) of one automatic command, or (None, None) while the dongle's automations are paused. follow:
        a further part of a command that has counted against the hour already. switches: it switches the unit on or
        off; that it is under way is stored before it leaves, the time once it is answered (it may leave late), and
        what was there before only where nothing of it was carried out."""
        now = self.monotonic()
        if not follow and self.hour.full(ref, now):
            # The pause first, with the notice's identity: both are of the moment the limit trips, whether they can
            # be stored or not. What cannot be stored waits, and the engine's passes take it up.
            # Nothing is raised, so that the caller takes back what it noted for this command.
            self._paused[ref] = now + self.hour.seconds
            self.hour.clear(ref)
            until = self._paused_wall[ref] = math.ceil(self.clock() + self.hour.seconds)
            # The notice's identity is made once for this pause and kept through every retry; the random part keeps
            # two pauses apart where the clock was set back into the second of an earlier one.
            self._pause_unsaved[ref, f"paused:{int(self.clock())}:{os.urandom(4).hex()}"] = (
                account_id, until, "Automations of this dongle are paused for an hour: they sent 12 commands within an "
                                   "hour.")
            await self._store_pause(ref)
            return None, None
        while not self.rate.allow("server", self.monotonic()):
            await self.pause(0.1)
        if switches:
            before = (await data.dongle_settings(self.db, account_id, ref))["switched_at"]
            kept = self._power_at.get(ref, -1e18)
            await data.set_dongle_settings(self.db, account_id, ref, switched_at=SWITCH_UNKNOWN)
        try:
            status, body = await self.commands.send_automatic(account_id, ref, fields)
        except BaseException:
            if switches:
                self._power_at[ref] = self.monotonic()          # it may have left
            raise
        # Where nothing left, nothing is marked as sent and this is not read.
        self._before_send[ref] = self.commands.published.get(ref, 0)
        if switches:
            if status in REFUSED and not self._applied(body) & {"state", "power", "mode"}:
                await data.set_dongle_settings(self.db, account_id, ref, switched_at=before)
                self._power_at[ref] = kept
            else:
                self._power_at[ref] = self.monotonic()
                await data.set_dongle_settings(self.db, account_id, ref, switched_at=math.ceil(self.clock()))
        # Only what the dongle judged counts against the hour; a try it could not take does not.
        if not follow and status in (200, 400, 413):
            self.hour.add(ref, self.monotonic())
        return status, body

    async def _mark(self, account_id, ref, rows, seq):
        for p in rows:
            await data.update_pending(self.db, account_id, ref, p["field"], p["due"], sends=p["sends"] + 1,
                                      sent_seq=seq, sent_at=int(self.clock()), only_power=None)
            self._sent_on[(ref, p["field"])] = self._connection.get(ref, 0)
            self._sent_after[(ref, p["field"])] = self._before_send.get(ref, 0)
            self._unconfirmed[(ref, p["field"])] = self.monotonic()

    async def _taken(self, account_id, ref, row, rows, body):
        self._backoff.pop(ref, None)
        seq = body.get("seq")
        await self._mark(account_id, ref, rows, seq if type(seq) is int and 0 <= seq <= 0xFFFF else None)
        for rule_id in {p["automation_id"] for p in rows if p["step"] != "restore"}:
            await data.update_automation(self.db, account_id, rule_id, last_result="sent")
        self._look_again(ref, CONFIRM_WAIT)
        await self._watch(row)          # the state that confirms it comes soon

    @staticmethod
    def _applied(body):
        text = body.get("applied") if isinstance(body, dict) else None
        return set(text.split(",")) if isinstance(text, str) else set()

    def _refused_for_now(self, ref, status, body):
        """Offline, busy, cleaning, too many, no answer: everything stays; the next try waits longer each time."""
        before = self._backoff.get(ref)
        delay = min(before[1] * 2, BACKOFF_MAX) if before else BACKOFF
        self._backoff[ref] = (self.monotonic() + delay, delay)
        self._look_again(ref, delay)
        log.info("an automation's command waits: status %s", status)

    async def _split(self, account_id, ref, row, rows, values, body, switches):
        """One unfit field refuses a whole command: the climate fields and each extra are sent again apart, and only
        what is refused with 400 is dropped."""
        groups = [[p for p in rows if p["field"] in CLIMATE]]
        groups += [[p] for p in rows if p["field"] not in CLIMATE]
        groups = [g for g in groups if g]
        for group in groups:
            status, answer = (400, body) if len(groups) == 1 else \
                await self._command(account_id, ref, {p["field"]: values[p["field"]] for p in group},
                                    switches=switches and any(p["field"] in ("power", "mode") for p in group))
            if status is None:
                return
            if status == 200:
                await self._taken(account_id, ref, row, group, answer)
            elif status in (400, 413):
                why = str(answer.get("error") or "refused")[:80]
                for p in group:
                    await self._drop(account_id, ref, p, f"refused: {why}", tell=True)
            else:
                self._refused_for_now(ref, status, answer)
                return

    async def _apart(self, account_id, ref, row, rows, values, body, switches, off_now):
        """The dongle refused a value of a command that puts the unit back after a clean, and stops at the first one it
        refuses. What it did not take is sent again apart: power with mode, then each other setting. A value to be put
        back that is refused is dropped at once and recorded on its rule; a rule's own value keeps waiting."""
        applied = self._applied(body)
        done = [p for p in rows if p["field"] in applied or ("state" in applied and p["field"] in CLIMATE)]
        await self._mark(account_id, ref, done, None)
        rest = [p for p in rows if p not in done]
        groups = [[p for p in rest if p["field"] in ("power", "mode")]]
        groups += [[p] for p in sorted(rest, key=lambda p: p["field"] not in CLIMATE)
                   if p["field"] not in ("power", "mode")]
        groups = [g for g in groups if g]
        refused, waits, counted = {}, None, False
        for group in groups:
            if len(groups) == 1 and not done:
                status, answer = 409, body          # this very command was the one refused
            else:
                await self.pause(SPACING)
                status, answer = await self._command(
                    account_id, ref, {p["field"]: values[p["field"]] for p in group}, follow=counted,
                    switches=switches and any(p["field"] in ("power", "mode") for p in group))
            if status is None:
                break
            power = any(p["field"] in ("power", "mode") for p in group)
            if status == 200:
                counted = True
                await self._taken(account_id, ref, row, group, answer)
            elif status in (400, 413) or value_refused(status, answer):
                why = str(answer.get("error") or "refused")[:80]
                for p in group:
                    if p["step"] == "restore":
                        await data.delete_pending(self.db, account_id, ref, p["field"], due=p["due"])
                        refused.setdefault(p["automation_id"], []).append(f"{p['field']} ({why})")
                    elif status == 409:
                        waits = (status, answer)
                    else:
                        await self._drop(account_id, ref, p, f"refused: {why}", tell=True)
                if power and off_now:
                    break                           # still off: the rest goes with the next "on"
            else:
                waits = (status, answer)
                break
        for rule_id, what in refused.items():
            rule = await data.automation(self.db, account_id, ref, rule_id)
            if rule:
                text = f"{rule['last_result']}; not put back: {', '.join(what)}"
                await data.update_automation(self.db, account_id, rule_id, last_result=text[:120])
        if waits:
            self._refused_for_now(ref, *waits)

    # ---------------------------------------------------------------- the self clean sequence
    async def _clean(self, account_id, ref, row, p, rows, seen, caps):
        """AUX and Haier take a start only while off: off, mode off, 20 s, start. Midea takes the start while it is on,
        and is switched on first where it is off. The step is stored, so a restart goes on where it was. "sending" is
        stored before the start leaves: a start is sent again only after an answer that says it was not taken. What the unit was like before is stored with the step and put back once the
        clean has ended."""
        state, now, wall = seen.state, self.monotonic(), int(self.clock())
        running, off = cleaning(state), state.get("mode") == "off"
        way, midea = autorules.clean_way(caps), caps.get("protocol") == "Midea"
        start = {"clean": True} if way == "extra" else {"clean_start": True}
        step, since = p["step"], p["step_at"]

        async def move(new, **more):
            # The time as it is stored, not as the pass began: a command may have been waited for in between.
            await data.update_pending(self.db, account_id, ref, "self_clean", p["due"], step=new,
                                      step_at=int(self.clock()), **more)
            if new != step:
                log.info("self clean of %s: step %s -> %s", ref, step, new)
            if new in ("start", "running"):
                self._cleaning.setdefault(ref, None)
                self._log_clean(ref, state, self.store.online(row))
            if new == "running" and caps.get("protocol") == "AUX":
                await self._observe_fan(account_id, row)
            self._look_again(ref, SETTLE if new == "settle" else TICK)

        async def finish(text, tell=False, restore=False, cleaned=False):
            note = None
            async with self.db.transaction() as tx:
                if restore:
                    await self._restore(tx, account_id, ref, p, cleaned)
                await data.delete_pending(tx, account_id, ref, "self_clean", due=p["due"])
                await data.update_automation(tx, account_id, p["automation_id"], last_result=text)
                if tell:
                    unrestored = " The unit was not put back as it was." if p["before_state"] and not restore else ""
                    note = await self._store_notice(tx, account_id, ref, f"clean:{p['automation_id']}:{p['due']}",
                                                    f"Self clean: {text}.{unrestored}")
            log.info("self clean of %s: step %s ended: %s", ref, step, text)
            self._cleaning.pop(ref, None)
            self._end_fan(ref, text)
            self._deliver(note)

        # When the state in hand came: how long the clean has been out of sight is counted with it.
        came = int(self.clock() - (now - seen.at))

        async def under_way(**more):
            await move("running", observed_at=came, **more)
            await data.update_automation(self.db, account_id, p["automation_id"], last_result="self clean running")

        if step in UNSTARTED and running:
            await under_way(only_power=None)
            return
        if step in ("sending", "start", "running"):
            self._cleaning.setdefault(ref, None)
            self._log_clean(ref, state, self.store.online(row))
        if step == "running":
            report = clean_report(state)
            observed = p["observed_at"] or since
            if observed - since >= clean_longest(caps):
                observed = since        # stored under a longer limit than this unit's: of another clean
            # The very last report that showed it, also where no pass of the engine came between.
            last = self._positive.get(ref, 0)
            if observed < last <= came and last - since < clean_longest(caps):
                observed = last
            if report is False and came - observed >= clean_longest(caps):
                # Out of sight for longer than a clean takes: what the unit was then is long past.
                await finish("the end of the self clean was not seen", tell=True)
            elif report is False:
                self._saw_clean(ref, account_id, ended=True)
                await finish("self clean done", restore=True, cleaned=True)
                return True
            elif wall - since >= clean_longest(caps):
                self._ignore_clean.add(ref)
                self._clean_seen[ref] = 0               # this flag holds nothing any more
                self._clean_unsaved[ref] = account_id
                await finish(f"self clean still reported after {clean_longest(caps) // 60} minutes" if report
                             else "the end of the self clean was not seen", tell=True)
            else:
                if caps.get("protocol") == "AUX" and ref not in self._fan:      # still running and not observed
                    await self._observe_fan(account_id, row, resumed=True)
                self._look_again(ref, TICK)
            return
        if step in ("sending", "start"):
            # The flag counts for this start only where it was first seen while the start could still show it: a later
            # one is another clean. One seen just before the step was stored came with the start's own answer.
            first = self._flag_since.get(ref)
            if first is None or first < since - TICK:
                first = came
            if running and first - since <= CLEAN_UNSEEN:
                await under_way()
            elif wall - since >= CLEAN_UNSEEN:
                await finish("clean not reported" if ref in self._watching
                             else "start sent, the clean was not seen: the dongle was away" if step == "start"
                             else "the start was sent without an answer and the clean was not seen", tell=True)
            else:
                self._look_again(ref, TICK)
            return
        if way not in ("extra", "command"):
            await self._drop(account_id, ref, p, "left out: " + autorules.field_problem("self_clean", True, caps),
                             tell=True)
            return
        # How the unit is now is what it is put back to: a state is asked for, unless the last one is young and came
        # after a person's last command. One that does not answer is not waited for longer than STATE_FRESH.
        if step is None and p["before_state"] is None:
            asked = self._before_asked.get(ref)
            if asked is None or asked[0] != p["due"]:
                if now - seen.at > STATE_FRESH or seen.at <= self._commanded.get(ref, -1e18):
                    self._before_asked[ref] = (p["due"], now)
                    await self._watch(row)
                    self._look_again(ref, STATE_FRESH)
                    return
            elif seen.at <= asked[1] and now - asked[1] < STATE_FRESH:
                self._look_again(ref, STATE_FRESH - (now - asked[1]))
                return
        if step is None and p["only_power"]:
            if p["only_power"] != ("off" if off else "on"):
                await self._drop(account_id, ref, p, f"skipped: the unit is not {p['only_power']}")
                return
            await self._judged(account_id, ref, rows, {(p["automation_id"], p["due"])})
        if step in ("off", "on"):
            wanted_off = step == "off"
            if off == wanted_off:
                if wanted_off:
                    await move("settle")
                else:
                    await self._send_start(account_id, ref, row, p, start, move, finish)
            elif wall - since >= CONFIRM_WAIT:
                if p["sends"] >= SENDS:
                    await finish("not confirmed by the unit", tell=True)
                else:
                    await self._send_power(account_id, ref, row, p, step, move, state, caps)
            else:
                self._look_again(ref, TICK)
            return
        if step == "settle":
            if not off:
                await data.update_pending(self.db, account_id, ref, "self_clean", p["due"], step=None, step_at=None)
                log.info("self clean of %s: step settle -> None, the unit is on again", ref)
            elif wall - since >= SETTLE:
                await self._send_start(account_id, ref, row, p, start, move, finish)
            else:
                self._look_again(ref, SETTLE - (wall - since))
            return
        # A unit that needs no switching: how it is now is how it was before.
        if p["before_state"] is None and off != midea:
            p["before_state"] = await self._remember(account_id, ref, p, state, caps)
        if midea:
            if off:
                await self._send_power(account_id, ref, row, p, "on", move, state, caps)
            else:
                await self._send_start(account_id, ref, row, p, start, move, finish)
        elif off:
            await move("settle", only_power=None)
        else:
            await self._send_power(account_id, ref, row, p, "off", move, state, caps)

    async def _remember(self, account_id, ref, p, state, caps):
        """Stores how the unit is on the clean's row; returns what was stored."""
        before = autorules.snapshot(state, caps)
        text = None if before is None else json.dumps(before, separators=(",", ":"))
        await data.update_pending(self.db, account_id, ref, "self_clean", p["due"], before_state=text)
        return text

    async def _restore(self, tx, account_id, ref, p, cleaned):
        """After a rule's clean: what the unit was like before is queued to be put back. A value that waits already is
        a newer wish for its setting and stays. A unit that is to be off gets no other setting. cleaned: a clean ran
        (not a refused start); what waits to be put back then is marked with the time in observed_at."""
        if not p["before_state"]:
            return
        before = json.loads(p["before_state"])
        rows = {r["field"]: r for r in await data.pending(tx, account_id, ref) if r["field"] != "self_clean"}
        if "power" in rows and json.loads(rows["power"]["value"]) is False:
            return
        if before.get("power") is False:
            wanted = {} if "power" in rows or "mode" in rows else {"power": False}
        else:
            wanted = {field: value for field, value in before.items() if field not in rows}
        for field, value in wanted.items():
            await data.put_pending(tx, account_id, ref, field, json.dumps(value), p["automation_id"], p["due"],
                                   p["position"], None, step="restore")
            self._unconfirmed.pop((ref, field), None)
            self._sent_on.pop((ref, field), None)
        if cleaned:
            for r in await data.pending(tx, account_id, ref):
                if r["step"] == "restore":
                    await data.update_pending(tx, account_id, ref, r["field"], r["due"], observed_at=int(self.clock()))

    async def _send_power(self, account_id, ref, row, p, step, move, state, caps):
        """Switches the unit for a clean: step "off" switches off, "on" switches on."""
        gap = await self._gap_left(account_id, ref)
        if gap > 0:
            self._look_again(ref, gap)
            return
        first = p["step"] is None
        if first:                       # stored before the command: its answer may be lost
            p["before_state"] = await self._remember(account_id, ref, p, state, caps)
        status, body = await self._command(account_id, ref, {"power": step == "on"}, switches=True)
        if first and status not in (200, 504):          # certainly not switched: looked at again next time
            await data.update_pending(self.db, account_id, ref, "self_clean", p["due"], before_state=None)
        if status == 200:
            self._backoff.pop(ref, None)
            await move(step, sends=p["sends"] + 1, only_power=None)
            await self._watch(row)
        elif status in (400, 413):
            await self._drop(account_id, ref, p, f"refused: {str(body.get('error') or '')[:80]}", tell=True)
        elif status is not None:
            self._refused_for_now(ref, status, body)

    async def _send_start(self, account_id, ref, row, p, start, move, finish):
        async def back(**step):
            await data.update_pending(self.db, account_id, ref, "self_clean", p["due"], **step)

        # Stored before the start leaves: after a stop of the server it is looked for, never sent blindly again.
        await back(step="sending", step_at=int(self.clock()))
        status, body = await self._command(account_id, ref, start)
        if status is None:
            await back(step=p["step"], step_at=p["step_at"])
            return
        error = str(body.get("error") or "")
        taken = status == 200 or (status == 409 and error.startswith("already cleaning"))
        if not taken and status not in REFUSED:
            log.info("self clean of %s: step %s -> sending, status %s", ref, p["step"], status)
            self._look_again(ref, TICK)
            await self._watch(row)
            return
        if taken:
            self._backoff.pop(ref, None)
            await move("start", only_power=None, sends=p["sends"] + 1, sent_at=int(self.clock()))
            await data.update_automation(self.db, account_id, p["automation_id"], last_result="sent")
            self._watching.add(ref)
            await self._watch(row)
        elif status in (400, 413):
            await finish(f"refused: {error[:80]}", tell=True, restore=True)     # no clean ran
        elif status == 409 and error.startswith("self clean only while the unit is off"):
            await back(step=None, step_at=None)
        else:
            await back(step=p["step"], step_at=p["step_at"])
            self._refused_for_now(ref, status, body)
