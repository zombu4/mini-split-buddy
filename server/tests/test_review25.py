# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Regression tests for the findings of the 25th review of the automations: one class for each."""
import asyncio
import contextlib
import datetime
import json
import unittest
import zoneinfo
from unittest import mock

from tests.autohelper import AutoCase, caps, every_clean_holds, stamp
from tests.test_automations import KINDS, LIMITS, OTHER_KINDS, CleanReports, RestoreAfterClean
from tests.test_notify import AUTH, ENDPOINT, UA_PUBLIC
from msbweb import data, db as database, locks, timing

ON = {"power": True, "mode": "cool"}
OFF = {"power": False}
START = {"clean": True}
OSLO = zoneinfo.ZoneInfo("Europe/Oslo")
TROMSO = (69.649, 18.956)


@contextlib.contextmanager
def arrivals(kind):
    """A queue that gets an entry for each use of a lock of this kind ("dongle", "login"). A use queues for the lock in
    the same turn, so whoever reads the entry knows the place in line is taken. The caller's own use is an entry too."""
    real, waiting = getattr(locks, kind), asyncio.Queue()

    def used(key):
        waiting.put_nowait(key)
        return real(key)

    with mock.patch.object(locks, kind, used):
        yield waiting


def midea():
    return caps("Midea", clean_extra=False, clean_command=True)


class Case(AutoCase):
    def path(self, unit, tail):
        return f"/api/v1/dongles/{unit.ref}{tail}"

    async def command(self, unit, fields):
        response = await self.user.call("POST", self.path(unit, "/command"), fields)
        self.assertEqual(response.status, 200, await response.text())
        await self.services.store.drain()

    async def row(self, unit, field="self_clean"):
        return next((p for p in await data.pending(self.db, self.user.id, unit.ref) if p["field"] == field), None)

    async def away(self, unit):
        """The unit has said what it can do, then goes."""
        await unit.offline()
        return unit

    async def restart(self, unit=None):
        self.engine = self.make_engine()
        await self.engine.refresh()
        if unit:
            await unit.online()


class CommandOrder(Case):
    """1: a person's command is not overtaken by a setting a flush had chosen already."""

    async def test_a_command_is_published_after_the_flush_that_was_under_way(self):
        unit = await self.unit(target=24)
        await self.rule(unit, at="07:00", actions={"target": 26})
        entered, gate, real = asyncio.Event(), asyncio.Event(), self.engine._command

        async def held_back(*args, **more):
            entered.set()
            await gate.wait()
            return await real(*args, **more)

        self.engine._command = held_back
        self.clock.now = stamp(4, 7)
        await unit.report()
        await self.engine.tick()
        await entered.wait()
        with arrivals("dongle") as waiting:
            manual = asyncio.create_task(self.command(unit, {"target": 20}))
            arrived = asyncio.create_task(waiting.get())
            # In line for the dongle; or, where the lock is not taken, done.
            await asyncio.wait([manual, arrived], return_when=asyncio.FIRST_COMPLETED)
        arrived.cancel()
        gate.set()
        await manual
        await self.engine.settle()
        await self.services.store.drain()
        self.assertEqual(unit.commands, [{"target": 26}, {"target": 20}])
        self.assertEqual(unit.state["target"], 20)
        self.assertEqual(await self.held(unit), {})


class CommandAndCleanPreparation(Case):
    """2: a person's power or mode command ends a clean that has not been started and would reverse it."""

    async def settling(self):
        unit = await self.unit()
        number = await self.rule(unit, at="07:00", actions={"self_clean": True})
        await self.at(4, 7)
        await self.step(1)
        self.assertEqual((await self.row(unit))["step"], "settle")
        return unit, number

    async def finish(self, unit):
        for seconds in (1, 21, 1, 181):
            await unit.report()
            await self.step(seconds)

    async def test_an_on_during_the_settle_is_not_switched_off_again(self):
        for fields in ({"power": True}, {"mode": "heat"}):
            with self.subTest(fields=fields):
                self.clock.now = stamp(4, 6)
                unit, number = await self.settling()
                await self.command(unit, fields)
                await self.finish(unit)
                self.assertEqual(unit.commands, [OFF, fields])
                self.assertEqual(await self.held(unit), {})
                self.assertIn("cancelled", (await self.held(unit, number))["last_result"])

    async def test_an_off_ends_a_midea_clean_that_waits_to_be_started(self):
        unit = await self.away(await self.unit(midea()))
        await self.rule(unit, at="07:00", actions={"self_clean": True})
        await self.at(4, 7)
        await unit.online()
        await self.command(unit, {"power": False})
        await self.finish(unit)
        self.assertEqual(unit.commands, [OFF])
        self.assertEqual(await self.held(unit), {})

    async def test_an_off_leaves_a_clean_that_wants_the_unit_off(self):
        unit, _ = await self.settling()
        await self.command(unit, {"power": False})
        await unit.report()
        await self.step(21)
        self.assertEqual(unit.commands, [OFF, OFF, START])

    async def test_a_clean_that_was_started_is_still_watched(self):
        unit, number = await self.settling()
        await unit.report()
        await self.step(21)
        await self.step(1)
        self.assertEqual((await self.row(unit))["step"], "running")
        await self.command(unit, {"mode": "heat"})
        self.assertEqual((await self.row(unit))["step"], "running")


class StartAcrossARestart(Case):
    """3: a start whose answer was lost is not sent again; its clean is looked for."""

    async def lost_start(self, answer=None):
        unit = await self.unit()
        number = await self.rule(unit, at="07:00", actions={"self_clean": True})
        await self.at(4, 7)
        await self.step(1)
        real = self.services.commands.send_automatic

        async def lost(*args):
            await real(*args)
            if answer:
                return answer
            raise RuntimeError("the server stops here")

        self.services.commands.send_automatic = lost
        with self.assertLogs("msbweb.automations", "INFO"):
            await self.step(21)
        del self.services.commands.send_automatic
        self.assertEqual(unit.commands, [OFF, START])
        return unit, number

    async def test_a_clean_that_ended_while_the_server_was_down_is_not_run_again(self):
        unit, number = await self.lost_start()
        unit.state["extras"]["clean"] = False
        self.clock.now += 3600
        await self.restart(unit)
        for seconds in (1, 21, 700):
            await self.step(seconds)
            await unit.report()
        self.assertEqual(unit.commands, [OFF, START])
        self.assertEqual(await self.held(unit), {})
        self.assertIn("not seen", (await self.held(unit, number))["last_result"])
        self.assertEqual(len([n for n in self.notices.sent if "not seen" in n[1]]), 1)

    async def test_a_clean_that_still_runs_is_taken_up(self):
        unit, _ = await self.lost_start()
        await self.restart(unit)
        await self.step(1)
        self.assertEqual((await self.row(unit))["step"], "running")
        self.assertEqual(unit.commands, [OFF, START])

    async def test_a_start_without_an_answer_is_not_sent_again(self):
        unit, _ = await self.lost_start((504, {"error": "no answer"}))
        unit.state["extras"]["clean"] = False
        for _ in range(12):
            await unit.report()
            await self.step(60)
        self.assertEqual(unit.commands, [OFF, START])

    async def test_a_refused_start_is_sent_again(self):
        unit = await self.unit()
        await self.rule(unit, at="07:00", actions={"self_clean": True})
        await self.at(4, 7)
        await self.step(1)
        unit.replies = [(409, {"error": "an update is running"})]
        await self.step(21)
        self.assertEqual((await self.row(unit))["step"], "settle")
        await unit.report()
        await self.step(31)
        self.assertEqual(unit.commands, [OFF, START, START])


class CompressorAcrossARestart(Case):
    """4: the time between automatic power changes also holds after a server restart."""

    async def switched_off(self, unit, clean=False):
        await self.rule(unit, at="07:00", actions=OFF)
        await self.rule(unit, at="07:01", actions={"self_clean": True} if clean else ON)
        await self.at(4, 7)

    async def test_an_on_waits_after_a_restart(self):
        unit = await self.unit()
        await self.switched_off(unit)
        await self.restart(unit)
        await self.at(4, 7, 1)
        self.assertEqual(unit.commands, [OFF])
        await self.at(4, 7, 6)
        self.assertEqual(unit.commands, [OFF, ON])

    async def test_a_switch_for_a_clean_waits_after_a_restart(self):
        unit = await self.unit(midea())
        await self.switched_off(unit, clean=True)
        await self.restart(unit)
        await self.at(4, 7, 1)
        self.assertEqual(unit.commands, [OFF])
        await self.at(4, 7, 6)
        self.assertEqual(unit.commands, [OFF, OFF | {"power": True}])

    async def test_a_switch_without_an_answer_counts(self):
        unit = await self.unit()
        unit.replies = [(504, {"error": "no answer"})]
        await self.switched_off(unit)
        unit.state["mode"] = "off"          # it was carried out
        await self.restart(unit)
        await self.at(4, 7, 1)
        self.assertEqual(unit.commands, [OFF])

    async def test_a_refused_switch_does_not_count(self):
        unit = await self.unit(mode="off")
        unit.replies = [(409, {"error": "an update is running"})]
        await self.rule(unit, at="07:00", actions=ON)
        await self.at(4, 7)
        await unit.report()
        await self.step(31)
        self.assertEqual(unit.commands, [ON, ON])


def oslo(year, month, day, hour=12):
    return int(datetime.datetime(year, month, day, hour, tzinfo=OSLO).timestamp())


class PolarCatchUp(Case):
    """5: a sunrise or sunset missed before weeks without one is still carried out."""

    def test_the_last_event_before_polar_night_and_day_is_found(self):
        cases = ((oslo(2026, 11, 1), oslo(2026, 12, 20), "rise"), (oslo(2026, 11, 1), oslo(2026, 12, 20), "set"),
                 (oslo(2027, 5, 1), oslo(2027, 6, 30), "rise"), (oslo(2027, 5, 1), oslo(2027, 6, 30), "set"))
        for start, until, which in cases:
            for offset, days in ((0, list(range(7))), (180, list(range(7))), (-180, [1]), (30, [0, 6])):
                with self.subTest(which=which, offset=offset, days=days, until=until):
                    due, date = timing.next_sun(which, offset, days, OSLO, TROMSO, start)
                    while True:             # the newest eligible occurrence before the gap
                        later = timing.next_sun(which, offset, days, OSLO, TROMSO, due, date)
                        if later[0] > until:
                            break
                        due, date = later
                    self.assertLess(due, until - 16 * 86400)
                    self.assertEqual(timing.last_sun(which, offset, days, OSLO, TROMSO, start, until), (due, date))
                    self.assertEqual(timing.last_sun(which, offset, days, OSLO, TROMSO, due, until), (due, date))

    async def test_a_missed_sunrise_is_sent_weeks_into_the_polar_night(self):
        await self.patch_account(timezone="Europe/Oslo", latitude=TROMSO[0], longitude=TROMSO[1])
        unit = await self.away(await self.unit())
        self.clock.now = oslo(2026, 11, 20)
        number = await self.rule(unit, trigger={"type": "sun", "event": "rise", "offset_min": 0,
                                                "days": list(range(7))}, actions=OFF)
        self.clock.now = oslo(2026, 12, 20)
        await unit.online()
        await self.step()
        self.assertEqual(unit.commands, [OFF])
        self.assertGreater((await self.held(unit, number))["next_due"], self.clock.now)


class RuleChangeAtOnce(Case):
    """6: a rule's edit and the removal of what it had waiting are one step."""

    async def test_a_cut_edit_leaves_no_action_of_a_disabled_rule(self):
        unit = await self.away(await self.unit())
        number = await self.rule(unit, at="07:00", actions=ON)
        await self.at(4, 7)

        async def cut(*args, **more):
            raise RuntimeError("the server stops here")

        with mock.patch.object(data, "delete_pending_of_rule", cut), self.assertLogs(level="ERROR"):
            response = await self.user.call("PATCH", self.path(unit, f"/automations/{number}"), {"enabled": False})
        self.assertEqual(response.status, 500)
        rule = await self.held(unit, number)
        self.assertEqual((rule["enabled"], await self.held(unit)), (True, ON))
        response = await self.user.call("PATCH", self.path(unit, f"/automations/{number}"), {"enabled": False})
        self.assertEqual(response.status, 200, await response.text())
        rule = await self.held(unit, number)
        self.assertEqual((rule["enabled"], rule["next_due"], await self.held(unit)), (False, None, {}))


class EditsSideBySide(Case):
    """7: an edit or a "run now" reads the rule only once the edit before it is stored."""

    async def queued(self, unit, *calls):
        """The calls, one after the other, while the dongle is held; returns their replies."""
        tasks = []
        with arrivals("dongle") as waiting:
            async with locks.dongle(unit.ref):
                waiting.get_nowait()
                for call in calls:
                    tasks.append(asyncio.create_task(self.user.call(*call)))
                    arrived = asyncio.create_task(waiting.get())
                    await asyncio.wait([tasks[-1], arrived], return_when=asyncio.FIRST_COMPLETED)
                    arrived.cancel()
        replies = await asyncio.gather(*tasks)
        self.assertEqual([r.status for r in replies], [200] * len(calls))
        return replies

    async def test_a_rename_does_not_switch_a_rule_on_again(self):
        unit = await self.unit()
        number = await self.rule(unit, at="07:00", actions=ON)
        path = self.path(unit, f"/automations/{number}")
        await self.queued(unit, ("PATCH", path, {"enabled": False}), ("PATCH", path, {"name": "new"}))
        rule = await self.held(unit, number)
        self.assertEqual((rule["enabled"], rule["name"]), (False, "new"))

    async def test_run_now_takes_the_actions_of_the_edit_before_it(self):
        unit = await self.away(await self.unit())
        number = await self.rule(unit, at="07:00", actions={"target": 20})
        path = self.path(unit, f"/automations/{number}")
        await self.queued(unit, ("PATCH", path, {"actions": {"target": 22}}), ("POST", path + "/run", {}))
        self.assertEqual(await self.held(unit), {"target": 22})


def pair_rule(name, at, power):
    return {"name": name, "trigger": {"type": "time", "at": at, "days": list(range(7))}, "actions": {"power": power}}


class OnAndOffPair(Case):
    """8: the on and off rules are saved together or not at all."""

    async def save(self, unit):
        return await self.user.call("POST", self.path(unit, "/automations/pair"),
                                    {"rules": [pair_rule("on", "07:00", True), pair_rule("off", "22:00", False)]})

    async def count(self, unit):
        return len(await data.automations(self.db, self.user.id, unit.ref))

    async def test_one_free_place_saves_neither(self):
        unit = await self.unit()
        for _ in range(19):
            await self.rule(unit, at="07:00", actions=OFF)
        self.assertEqual((await self.save(unit)).status, 409)
        self.assertEqual(await self.count(unit), 19)

    async def test_two_free_places_save_both(self):
        unit = await self.unit()
        for _ in range(18):
            await self.rule(unit, at="07:00", actions=OFF)
        response = await self.save(unit)
        self.assertEqual(response.status, 200, await response.text())
        self.assertEqual(await self.count(unit), 20)
        for number in (await response.json())["ids"]:
            self.assertIsNotNone((await self.held(unit, number))["next_due"])

    async def test_a_bad_second_rule_saves_neither(self):
        unit = await self.unit()
        response = await self.user.call("POST", self.path(unit, "/automations/pair"),
                                        {"rules": [pair_rule("on", "07:00", True), pair_rule("off", "", False)]})
        self.assertEqual((response.status, await self.count(unit)), (400, 0))


class OffAndClean(Case):
    """9: "switch off" and "self clean" in one rule are refused."""

    async def test_saving_is_refused_with_a_reason(self):
        unit = await self.unit()
        for actions in ({"power": False, "self_clean": True}, {"mode": "off", "self_clean": True}):
            with self.subTest(actions=actions):
                response = await self.user.call("POST", self.path(unit, "/automations"), {
                    "name": "n", "trigger": {"type": "filter"}, "actions": actions})
                self.assertEqual(response.status, 400)
                self.assertIn("switches the unit off", (await response.json())["error"])

    async def test_a_rule_stored_before_can_be_switched_off_and_is_not_copied(self):
        unit, other = await self.unit(), await self.unit()
        rule = {"name": "old", "enabled": True, "ref": unit.ref, "trigger": {"type": "filter"},
                "only_if": {"power": None, "from": None, "to": None},
                "actions": {"power": False, "self_clean": True}, "notify": {"on": False}}
        number = await data.add_automation(self.db, self.user.id, unit.ref, rule)
        response = await self.user.call("PATCH", self.path(unit, f"/automations/{number}"), {"enabled": False})
        self.assertEqual(response.status, 200, await response.text())
        self.assertFalse((await self.held(unit, number))["enabled"])
        response = await self.user.call("POST", self.path(other, "/automations/copy"), {"from": unit.ref})
        self.assertEqual((await response.json())["copied"], 0)


class StaleStateAndWaitingValue(Case):
    """10: an old state that shows the value does not discard it."""

    async def test_the_value_is_sent_where_no_newer_state_comes(self):
        unit = await self.unit(target=22)
        await self.rule(unit, at="07:00", actions={"target": 22})
        self.clock.now = stamp(4, 6, 58)
        await unit.report()
        unit.state["target"] = 25           # changed with the remote; the dongle's next report is late
        self.clock.now = stamp(4, 7)
        await self.step()
        self.assertEqual((await self.held(unit), unit.commands), ({"target": 22}, []))
        await self.step(6)
        self.assertEqual(unit.commands, [{"target": 22}])

    async def test_a_power_value_sent_that_way_keeps_the_compressor_time(self):
        unit = await self.unit()
        await self.rule(unit, at="07:00", actions={"power": True})
        await self.rule(unit, at="07:01", actions=OFF)
        self.clock.now = stamp(4, 6, 58)
        await unit.report()
        self.clock.now = stamp(4, 7)
        await self.step()
        await self.step(6)
        self.assertEqual(unit.commands, [{"power": True}])
        await self.at(4, 7, 1)
        self.assertEqual(unit.commands, [{"power": True}])


class PushSideBySide(Case):
    """11: ownership and the limit are looked at in the transaction that writes."""

    async def subscribe(self, user, endpoint=ENDPOINT, auth=AUTH):
        return await user.call("POST", "/api/v1/push/subscriptions",
                               {"endpoint": endpoint, "p256dh": UA_PUBLIC, "auth": auth, "enroll": True})

    async def test_eight_devices_and_no_more(self):
        for n in range(7):
            self.assertEqual((await self.subscribe(self.user, f"{ENDPOINT}{n}")).status, 200)
        real = database._Queries.fetch

        async def slow(queries, sql, args=()):
            rows = await real(queries, sql, args)
            if "push_subscriptions" in sql:
                await asyncio.sleep(0.05)       # every request has looked before the first writes
            return rows

        with mock.patch.object(database._Queries, "fetch", slow):
            replies = await asyncio.gather(*(self.subscribe(self.user, f"{ENDPOINT}more{n}") for n in range(5)))
        self.assertEqual(sorted(r.status for r in replies), [200, 409, 409, 409, 409])
        self.assertEqual(len(await data.push_subscriptions(self.db, self.user.id)), 8)

    async def test_one_address_goes_to_the_account_with_its_keys_only(self):
        bob = await self.sign_in("bob")
        for n in range(6):
            with self.subTest(n=n):
                other = "A" * len(AUTH)
                replies = await asyncio.gather(self.subscribe(self.user, f"{ENDPOINT}{n}"),
                                               self.subscribe(bob, f"{ENDPOINT}{n}", other))
                self.assertEqual(sorted(r.status for r in replies), [200, 409])

    async def test_the_same_registration_twice_at_once(self):
        replies = await asyncio.gather(*(self.subscribe(self.user) for _ in range(4)))
        self.assertEqual([r.status for r in replies], [200] * 4)
        self.assertEqual(len({(await r.json())["id"] for r in replies}), 1)


class LateEndOfAClean(Case):
    """12: a "not cleaning" after a longer time unseen than a clean takes is not its end."""

    report = CleanReports.report
    started = CleanReports.started

    async def outage(self, kind, seconds):
        self.notices.sent.clear()
        unit, number = await self.started(kind)
        await self.report(unit, kind, "off", True)
        await self.step(2)
        self.assertEqual((await self.row(unit))["step"], "running")
        await unit.offline()
        await self.step(2)
        self.clock.now += seconds
        unit.send("online", b"1")
        unit.send("caps", unit.caps)
        await self.report(unit, kind, "off", False)
        await self.step(1)
        return unit, (await self.held(unit, number))["last_result"]

    async def test_an_outage_longer_than_a_clean_puts_nothing_back(self):
        for kind in ("Midea", "AUX", "Haier", "TCL"):
            with self.subTest(kind=kind):
                unit, result = await self.outage(kind, LIMITS[kind] + 60)
                self.assertEqual(result, "the end of the self clean was not seen")
                self.assertEqual(await self.held(unit), {})
                self.assertEqual([n[1] for n in self.notices.sent if n[0] == unit.ref],
                                 ["Self clean: the end of the self clean was not seen. "
                                  "The unit was not put back as it was."])

    async def test_a_shorter_outage_still_ends_the_clean(self):
        for kind in ("Midea", "AUX", "Haier", "TCL"):
            with self.subTest(kind=kind):
                _, result = await self.outage(kind, LIMITS[kind] - 60)
                self.assertEqual(result, "self clean done")

    async def test_the_last_sight_of_the_clean_is_kept_across_a_restart(self):
        unit, _ = await self.started("AUX")
        await self.report(unit, "AUX", "off", True)
        await self.step(2)
        self.clock.now += 3600
        await self.report(unit, "AUX", "off", True)
        await self.step()
        await self.restart()
        self.clock.now += 1200          # 80 minutes after the start, 20 after it was last seen
        unit.send("online", b"1")
        unit.send("caps", unit.caps)
        await self.report(unit, "AUX", "off", False)
        await self.step(1)
        self.assertNotIn("self_clean", await self.held(unit))
        self.assertEqual([n for n in self.notices.sent if "not seen" in n[1]], [])


class CancelledRestoreValue(Case):
    """M1: cancelling one value that was to be put back is said."""

    def prepare(self):
        super().prepare()
        every_clean_holds(self)

    cleaning_unit = RestoreAfterClean.cleaning_unit
    run_clean = RestoreAfterClean.run_clean
    end_clean = RestoreAfterClean.end_clean

    async def test_a_notice_where_the_unit_differs_and_none_where_it_does_not(self):
        unit, _ = await self.cleaning_unit("AUX")
        await self.end_clean(unit, "AUX", target=26.0)
        for field, notices in (("target", 1), ("fan", 0)):
            with self.subTest(field=field):
                self.notices.sent.clear()
                response = await self.user.call("DELETE", self.path(unit, f"/automation-pending/{field}"))
                self.assertEqual(response.status, 200, await response.text())
                self.assertEqual(len([n for n in self.notices.sent if "not put back" in n[1]]), notices)


if __name__ == "__main__":
    unittest.main()
