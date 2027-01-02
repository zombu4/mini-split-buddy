# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Regression tests for the findings of the 29th review of the automations: one class for each. Where an order matters
it is set at the lock boundary or by a gate, never by waiting a while."""
import asyncio
import contextlib
import unittest
from unittest import mock

from tests.autohelper import stamp
from tests.test_automations import CleanReports
from tests.test_review25 import OFF, ON, START, Case, arrivals, midea, pair_rule
from msbweb import data, locks

STOP = RuntimeError("the server stops here")


class Stops(Case):
    @contextlib.contextmanager
    def stops_after_publishing(self, name="send_automatic"):
        """The command reaches the dongle; the server stops before it has dealt with the answer."""
        real = getattr(self.services.commands, name)

        async def cut(*args):
            await real(*args)
            raise STOP

        with mock.patch.object(self.services.commands, name, cut), self.assertLogs(level="ERROR"):
            yield


class CompressorTime(Stops):
    """4: the pause between automatic switches counts from when the command left, not from when it was chosen."""

    async def rules(self, unit):
        await self.rule(unit, at="07:00", actions=OFF)
        await self.rule(unit, at="07:05", actions=ON)

    async def test_a_command_that_left_late_counts_from_its_answer(self):
        unit = await self.unit()
        await self.rules(unit)
        self.clock.now = stamp(4, 7)
        await unit.report()
        with arrivals("login") as waiting:
            async with locks.login(unit.login):
                waiting.get_nowait()                    # this test's own
                await self.engine.tick()
                await waiting.get()                     # the command waits for the login's lock
                self.clock.now += 8
        await self.engine.settle()
        await self.services.store.drain()
        self.assertEqual(unit.commands, [OFF])
        await self.restart(unit)
        await self.at(4, 7, 5)                          # 292 s after it left
        self.assertEqual(unit.commands, [OFF])
        await self.at(4, 7, 6)
        self.assertEqual(unit.commands, [OFF, ON])

    async def test_a_command_the_server_did_not_see_the_end_of_counts_from_the_new_start(self):
        unit = await self.unit()
        await self.rules(unit)
        with self.stops_after_publishing():
            await self.at(4, 7)
        self.clock.now = stamp(4, 7, 4)
        await self.restart(unit)
        await self.at(4, 7, 5)
        self.assertEqual(unit.commands, [OFF])
        await self.at(4, 7, 10)
        self.assertEqual(unit.commands, [OFF, ON])

    async def test_an_unknown_history_after_the_upgrade_takes_the_full_time(self):
        unit = await self.unit()
        await data.set_dongle_settings(self.db, self.user.id, unit.ref, switched_at=-1)     # as 007 leaves it
        await self.rule(unit, at="07:00", actions=OFF)
        self.clock.now = stamp(4, 6, 59)
        await self.restart(unit)
        await self.at(4, 7)
        self.assertEqual(unit.commands, [])
        await self.at(4, 7, 4)
        self.assertEqual(unit.commands, [OFF])


class OldOffAndClean(Case):
    """9: a stored rule with "switch off" and "self clean" is switched off at the upgrade and refused by "run now"."""

    async def legacy(self, unit):
        rule = {"name": "old", "enabled": True, "ref": unit.ref,
                "trigger": {"type": "time", "at": "07:00", "days": list(range(7))},
                "only_if": {"power": None, "from": None, "to": None},
                "actions": {"power": False, "self_clean": True}, "notify": {"on": False}}
        number = await data.add_automation(self.db, self.user.id, unit.ref, rule)
        await data.update_automation(self.db, self.user.id, number, next_due=stamp(4, 7))
        return number

    async def test_the_upgrade_switches_it_off_and_tells_the_owner(self):
        unit = await self.unit()
        number = await self.legacy(unit)
        await self.restart(unit)
        rule = await self.held(unit, number)
        self.assertEqual((rule["enabled"], rule["next_due"]), (False, None))
        self.assertIn("cannot be in one rule", rule["last_result"])
        self.assertEqual(len([n for n in self.notices.sent if n[0] == unit.ref and "switched off" in n[1]]), 1)
        await self.at(4, 7)
        self.assertEqual((unit.commands, await self.held(unit)), ([], {}))
        await self.restart(unit)
        self.assertEqual(len(self.notices.sent), 1)

    async def test_run_now_refuses_it(self):
        unit = await self.unit()
        number = await self.legacy(unit)
        response = await self.user.call("POST", self.path(unit, f"/automations/{number}/run"), {})
        self.assertEqual(response.status, 409, await response.text())
        self.assertEqual(await self.held(unit), {})


class OldReportAfterASend(Case):
    """10: a report that was there before the value was sent does not confirm it."""

    async def test_only_a_later_report_confirms(self):
        unit = await self.unit(target=22)
        await self.rule(unit, at="07:00", actions={"target": 22})
        self.clock.now = stamp(4, 6, 58)
        await unit.report()
        unit.state["target"] = 25           # changed with the remote; the dongle's next report is late
        unit.applies = False
        self.clock.now = stamp(4, 7)
        await self.step()
        await self.step(6)
        self.assertEqual(unit.commands, [{"target": 22}])
        await self.step(1)
        self.assertEqual(await self.held(unit), {"target": 22})
        await unit.report(target=22)
        await self.step(1)
        self.assertEqual(await self.held(unit), {})


class CommandAndAStop(Stops):
    """New 1: a website command the dongle took is not undone by an older waiting setting after a stop."""

    async def waiting(self, actions):
        unit = await self.away(await self.unit(target=24))
        await self.rule(unit, at="07:00", actions=actions)
        await self.at(4, 7)
        await unit.online()
        return unit

    async def cut_command(self, unit, fields, after):
        """The command is published and answered; the server stops at removal number `after` of a waiting setting."""
        real, count = data.delete_pending, []

        async def cut(*args, **more):
            count.append(1)
            if len(count) == after:
                raise STOP
            return await real(*args, **more)

        with mock.patch.object(data, "delete_pending", cut), self.assertLogs(level="ERROR"):
            response = await self.user.call("POST", self.path(unit, "/command"), fields)
        self.assertEqual(response.status, 500)
        await self.services.store.drain()

    async def test_a_restart_after_the_acknowledgement_does_not_send_the_old_value(self):
        unit = await self.waiting({"target": 26})
        await self.cut_command(unit, {"target": 20}, 1)
        await self.restart(unit)
        await self.step(1)
        self.assertEqual((unit.commands, unit.state["target"]), ([{"target": 20}], 20))
        self.assertEqual(await self.held(unit), {})

    async def test_a_command_with_two_fields_is_not_left_half_dealt_with(self):
        unit = await self.waiting({"target": 26, "fan": "high"})
        await self.cut_command(unit, {"target": 20, "fan": "low"}, 2)
        self.assertEqual(await self.held(unit), {"target": 26, "fan": "high"})
        await self.restart(unit)
        await self.step(1)
        self.assertEqual(unit.commands, [{"target": 20, "fan": "low"}])
        self.assertEqual(await self.held(unit), {})

    async def test_a_stop_before_the_answer_counts_the_command_as_taken(self):
        unit = await self.waiting({"target": 26})
        with self.stops_after_publishing("send"):
            response = await self.user.call("POST", self.path(unit, "/command"), {"target": 20})
        self.assertEqual(response.status, 500)
        await self.restart(unit)
        await self.step(1)
        self.assertEqual(unit.commands, [{"target": 20}])

    async def test_a_rule_that_fires_after_the_restart_keeps_its_newer_value(self):
        unit = await self.waiting({"target": 26})
        await self.rule(unit, at="07:10", actions={"target": 28})
        await self.cut_command(unit, {"target": 20}, 1)
        await self.restart(unit)
        await self.at(4, 7, 10)
        self.assertEqual(unit.commands, [{"target": 20}, {"target": 28}])

    async def test_a_command_without_an_answer_replaces_what_waits(self):
        unit = await self.waiting({"target": 26})
        unit.replies = [(504, {"error": "no answer"})]
        response = await self.user.call("POST", self.path(unit, "/command"), {"target": 20})
        self.assertEqual(response.status, 504)
        self.assertEqual(await self.held(unit), {})

    async def test_a_refused_command_leaves_what_waits_and_no_stored_command(self):
        unit = await self.waiting({"target": 26})
        unit.replies = [(409, {"error": "an update is running"})]
        response = await self.user.call("POST", self.path(unit, "/command"), {"target": 20})
        self.assertEqual(response.status, 409)
        self.assertEqual(await self.held(unit), {"target": 26})
        self.assertIsNone((await data.dongle_settings(self.db, self.user.id, unit.ref))["manual"])


class CommandThatCannotBeSent(Case):
    """Found while fixing new 1: a value JSON cannot carry is refused, and leaves no stored command."""

    async def test_it_is_refused_and_what_waits_stays(self):
        unit = await self.away(await self.unit())
        await self.rule(unit, at="07:00", actions={"target": 26})
        await self.at(4, 7)
        await unit.online()
        for value in (float("nan"), float("inf"), "\ud800"):
            with self.subTest(value=value):
                response = await self.user.call("POST", self.path(unit, "/command"), {"target": value})
                self.assertEqual(response.status, 400, await response.text())
                self.assertEqual(await self.held(unit), {"target": 26})
                self.assertIsNone((await data.dongle_settings(self.db, self.user.id, unit.ref))["manual"])


class FilterRuleEditedAtTheLock(Case):
    """New 2: a filter rule switched off while its firing waits for the dongle does not fire."""

    async def test_the_rule_is_read_again_under_the_lock(self):
        unit = await self.away(await self.unit())
        number = await self.rule(unit, trigger={"type": "filter"}, actions=ON)
        await data.set_dongle_settings(self.db, self.user.id, unit.ref, filter_hours=1, run_seconds=3600)
        with arrivals("dongle") as waiting:
            async with locks.dongle(unit.ref):
                waiting.get_nowait()
                edit = asyncio.create_task(self.user.call("PATCH", self.path(unit, f"/automations/{number}"),
                                                          {"enabled": False}))
                await waiting.get()                     # the edit is first in line
                filtering = asyncio.create_task(self.engine._filter(self.user.id, unit.ref))
                await waiting.get()                     # the filter has read the rule as it was
        self.assertEqual((await edit).status, 200)
        await filtering
        self.assertEqual(await self.held(unit), {})


class PairAndAStop(Case):
    """New 3: the first times of saved rules are stored with them, counted from one moment."""

    @contextlib.contextmanager
    def stops_at_the_second_later_write(self):
        real, count = self.engine.schedule, []

        async def cut(*args, **more):
            count.append(1)
            if len(count) == 2:
                raise STOP
            return await real(*args, **more)

        with mock.patch.object(self.engine, "schedule", cut):
            yield

    async def test_both_first_times_are_there_after_a_restart(self):
        unit = await self.unit()
        with self.stops_at_the_second_later_write():
            await self.user.call("POST", self.path(unit, "/automations/pair"),
                                 {"rules": [pair_rule("on", "07:00", True), pair_rule("off", "07:05", False)]})
        self.clock.now = stamp(4, 7, 6)
        await self.restart(unit)
        await self.step()
        self.assertEqual((unit.commands, unit.state["mode"]), ([OFF], "off"))

    async def test_copied_rules_are_stored_with_their_times(self):
        unit, other = await self.unit(), await self.unit()
        await self.rule(unit, at="07:00", actions=ON)
        await self.rule(unit, at="07:05", actions=OFF)
        with self.stops_at_the_second_later_write():
            await self.user.call("POST", self.path(other, "/automations/copy"), {"from": unit.ref})
        rules = await data.automations(self.db, self.user.id, other.ref)
        self.assertEqual([r["next_due"] for r in rules], [stamp(4, 7), stamp(4, 7, 5)])


class NewReportDuringADecision(Case):
    """New 4: a value is not dropped as "set so already" on a report that a newer one has replaced."""

    async def test_the_decision_is_made_again(self):
        unit = await self.unit(target=22)
        await self.rule(unit, at="07:00", actions={"target": 22})
        self.clock.now = stamp(4, 7)
        await unit.report()
        real, done = self.engine.capabilities, []

        async def another_report_comes(*args):
            found = await real(*args)
            if not done:
                done.append(1)
                await unit.report(target=25)
            return found

        self.engine.capabilities = another_report_comes
        await self.step()
        self.assertEqual(await self.held(unit), {"target": 22})
        await self.step()
        self.assertEqual(unit.commands, [{"target": 22}])


class UnrelatedCleanAfterAStart(Case):
    """New 5: a clean first seen after the start's time is over is not the one that was started."""

    async def check(self, step, replies):
        unit = await self.unit()
        unit.cleans = False
        number = await self.rule(unit, at="07:00", actions={"self_clean": True})
        await self.at(4, 7)
        await self.step(1)
        unit.replies = list(replies)
        await self.step(21)
        self.assertEqual((await self.row(unit))["step"], step)
        await unit.offline()
        self.clock.now += 3600
        unit.state["mode"], unit.state["extras"]["clean"] = "off", True    # started by hand meanwhile
        await self.restart(unit)
        await self.step()
        self.assertIsNone(await self.row(unit))
        self.assertIn("not seen", (await self.held(unit, number))["last_result"])
        await unit.report(extras={"clean": False})
        await self.step(1)
        self.assertEqual(await self.held(unit), {})
        self.assertEqual(unit.commands, [OFF, START])

    async def test_after_an_answered_start(self):
        await self.check("start", [])

    async def test_after_a_start_without_an_answer(self):
        await self.check("sending", [(504, {"error": "no answer"})])


class LastSightOfAClean(Case):
    """New 6: the time a clean was out of sight counts from the very last report that showed it."""

    report = CleanReports.report
    started = CleanReports.started

    async def running(self, kind):
        unit, number = await self.started(kind)
        await self.report(unit, kind, "off", True)
        await self.step(2)
        self.assertEqual((await self.row(unit))["step"], "running")
        return unit, number

    async def back(self, unit, kind, at, clean):
        self.clock.now = at
        unit.send("online", b"1")
        unit.send("caps", unit.caps)
        await self.report(unit, kind, "off", clean)
        await self.step()

    async def result(self, unit, number):
        return (await self.held(unit, number))["last_result"]

    async def seen_again(self, kind, stored=True, restart=False):
        """A second report 20 s after the clean was first seen; returns (unit, rule, the time of it)."""
        unit, number = await self.running(kind)
        self.clock.now += 18
        await self.report(unit, kind, "off", True)
        if stored:
            await self.step()
        last = self.clock.now
        await unit.offline()
        if restart:
            await self.restart()
        return unit, number, last

    async def test_the_last_report_counts_at_the_limit(self):
        for stored, restart in ((True, False), (False, False), (True, True)):
            for late, result in ((-10, "self clean done"), (0, "the end of the self clean was not seen")):
                with self.subTest(stored=stored, restart=restart, late=late):
                    self.clock.now = stamp(4, 6)
                    unit, number, last = await self.seen_again("Midea", stored, restart)
                    await self.back(unit, "Midea", last + 2700 + late, False)
                    self.assertEqual(await self.result(unit, number), result)

    async def test_a_dongle_without_power_while_the_clean_ends(self):
        """Seen live, 2027-01-01: no power for 11 minutes, then the clean still reported for a while, then not."""
        unit, number = await self.running("AUX")
        for _ in range(10):
            self.clock.now += 60
            await self.report(unit, "AUX", "off", True)
            await self.step()
        last = self.clock.now
        await unit.offline()
        await self.back(unit, "AUX", last + 660, True)
        for _ in range(3):
            self.clock.now += 60
            await self.report(unit, "AUX", "off", True)
            await self.step()
        await self.report(unit, "AUX", "off", False)
        await self.step(1)
        self.assertEqual(await self.result(unit, number), "self clean done")
        held = await self.held(unit)
        self.assertNotIn("self_clean", held)
        self.assertEqual(held.get("mode"), "cool")

    async def test_the_outage_counts_from_the_last_sight_before_it(self):
        for late, result in ((-10, "self clean done"), (0, "the end of the self clean was not seen")):
            with self.subTest(late=late):
                self.clock.now = stamp(4, 6)
                unit, number = await self.running("AUX")
                self.clock.now += 600
                await self.report(unit, "AUX", "off", True)
                await self.step()
                last = self.clock.now
                await unit.offline()
                await self.back(unit, "AUX", last + 4500 + late, False)
                self.assertEqual(await self.result(unit, number), result)


if __name__ == "__main__":
    unittest.main()
