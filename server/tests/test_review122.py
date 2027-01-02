# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Regression tests for the findings of the 122nd review of the server."""
import asyncio
import time
import unittest
from unittest import mock

from tests import test_automations as automation
from tests.autohelper import AutoCase, caps, every_clean_holds, stamp
from tests.test_notify import AUTH, ENDPOINT, UA_PUBLIC
from msbweb import data, notify, security

ALL_DAYS = list(range(7))


class PushOnly(AutoCase):
    """An account that has only Push on, the app's own notifier, and a push service that answers 503 first."""

    async def asyncSetUp(self):
        await super().asyncSetUp()
        self.posts, self.statuses = 0, []

        async def post(url, body, headers):
            self.posts += 1
            return self.statuses.pop(0) if self.statuses else 201

        self.services.webpush.post = post
        self.notifier = self.engine.notify = self.services.notifier
        self.notifier.monotonic = self.clock
        response = await self.user.call("POST", "/api/v1/push/subscriptions",
                                        {"endpoint": ENDPOINT, "p256dh": UA_PUBLIC, "auth": AUTH, "enroll": True})
        self.assertEqual(response.status, 200)
        await self.patch_account(notify_web=False, notify_push=True)

    def failing(self):
        self.statuses, self.posts = [503], 0

    async def restart(self, unit):
        """A new engine and a new notifier over the same database."""
        s = self.services
        self.notifier = s.notifier = notify.Notifier(self.db, s.hub, s.mailer, s.webpush, s.spawn,
                                                     monotonic=self.clock)
        self.engine = self.make_engine()
        self.engine.notify = self.notifier
        await self.engine.refresh()
        await unit.online()

    async def texts(self):
        await self.services.settle()
        return [note["text"] for note in await data.outbox(self.db)]

    async def arrives(self, part):
        """One notice with this part waits after the failure; it is delivered later, once."""
        waiting = await self.texts()
        self.assertEqual((self.posts, len(waiting)), (1, 1), waiting)
        self.assertIn(part, waiting[0])
        for _ in range(2):
            await self.step(31)
            left = await self.texts()                   # waits for the delivery before the count is read
            self.assertEqual((self.posts, left), (2, []))


class Operational(PushOnly):
    async def test_a_clean_given_up_is_told_after_a_restart(self):
        unit = await self.unit()
        number = await self.rule(unit, at="07:00", actions={"self_clean": True})
        await self.at(4, 7)
        for seconds in (1, 21, 1):
            await self.step(seconds)
        self.assertEqual((await data.pending(self.db, self.user.id, unit.ref))[0]["step"], "running")
        self.failing()
        self.clock.now += 76 * 60
        await unit.report()
        with self.assertLogs("msbweb.webpush", "WARNING"):
            await self.step()
            await self.services.settle()
        self.assertEqual((await self.held(unit, number))["last_result"], "self clean still reported after 75 minutes")
        commands = list(unit.commands)
        await self.restart(unit)
        await self.arrives("still reported after 75 minutes. The unit was not put back")
        self.assertEqual((unit.commands, await self.held(unit)), (commands, {}))

    async def test_an_old_rule_switched_off_is_told(self):
        unit = await self.unit()
        rule = {"name": "old", "enabled": True, "ref": unit.ref,
                "trigger": {"type": "time", "at": "07:00", "days": ALL_DAYS},
                "only_if": {"power": None, "from": None, "to": None},
                "actions": {"power": False, "self_clean": True}, "notify": {"on": False}}
        await data.add_automation(self.db, self.user.id, unit.ref, rule)
        self.failing()
        with self.assertLogs("msbweb.webpush", "WARNING"):
            await self.restart(unit)
            await self.step()
            await self.services.settle()
        await self.arrives('The automation "old" was switched off')

    async def test_a_setting_not_applied_is_told(self):
        unit = await self.unit()
        await self.rule(unit, at="07:00", actions={"target": 20})
        unit.replies = [(400, {"error": "no such temperature"})]
        self.failing()
        with self.assertLogs("msbweb.webpush", "WARNING"):
            await self.at(4, 7)
            await self.services.settle()
        await self.arrives("was not applied: refused: no such temperature")

    async def test_a_pause_is_recorded_once_and_told(self):
        unit = await self.unit()
        await self.rule(unit, at="07:00", actions={"target": 20})
        for _ in range(12):
            self.engine.hour.add(unit.ref, stamp(4, 7))
        self.failing()
        with self.assertLogs("msbweb.webpush", "WARNING"):
            await self.at(4, 7)
            await self.services.settle()
        await self.arrives("paused for an hour")
        self.assertEqual((unit.commands, await self.held(unit)), ([], {"target": 20}))


    async def test_a_pause_holds_though_its_notice_cannot_be_stored(self):
        """124th review: the limit trips a second before the oldest command leaves the hour, and the database takes no
        notice then."""
        unit = await self.unit()
        await self.rule(unit, at="07:00", actions={"target": 20})
        for _ in range(12):
            self.engine.hour.add(unit.ref, stamp(4, 7) - 3599)
        real, down, stored = data.add_outbox, True, []

        async def add_outbox(db, account_id, ref, event, *args):
            if down and event.startswith("paused:"):
                raise ConnectionError("the database is away")
            note = await real(db, account_id, ref, event, *args)
            stored.append((event, note["text"] if note else None))
            return note

        with mock.patch.object(data, "add_outbox", add_outbox):
            with self.assertLogs("msbweb.automations", "WARNING"):
                await self.at(4, 7)
                for _ in range(2):                          # the oldest of the twelve has left the hour
                    await unit.report()
                    await self.step(2)
            self.assertEqual((unit.commands, stored, await self.texts()), ([], [], []))
            down = False
            await self.step(2)                              # stored while the dongle is paused
            self.assertEqual([event.rsplit(":", 1)[0] for event, _ in stored], [f"paused:{stamp(4, 7)}"])
            self.assertRegex(stored[0][0], r":[0-9a-f]{8}\Z")
            self.assertIn("paused for an hour", stored[0][1])
            for seconds in (900, 900, 900, 890):            # to four seconds before the hour's end
                self.clock.now += seconds
                await unit.report()
                await self.step()
            await self.services.settle()
        self.assertEqual((unit.commands, await self.held(unit)), ([], {"target": 20}))
        self.assertEqual((len(stored), self.posts, await data.outbox(self.db)), (1, 1, []))
        await unit.report()
        await self.step(10)
        self.assertTrue(unit.commands)                      # the hour is over


class NotPutBack(PushOnly):
    cleaning_unit, run_clean = automation.RestoreAfterClean.cleaning_unit, automation.RestoreAfterClean.run_clean
    row, end_clean = automation.RestoreAfterClean.row, automation.RestoreAfterClean.end_clean

    def prepare(self):
        super().prepare()
        every_clean_holds(self)

    async def held_back_values(self):
        unit, number = await self.cleaning_unit("AUX")
        await self.end_clean(unit, "AUX", target=26.0)
        self.assertIsNotNone(await self.row(unit, "power"))
        self.failing()
        return unit, f"/api/v1/dongles/{unit.ref}/automations/{number}"

    async def told_after(self, change, part):
        with self.assertLogs("msbweb.webpush", "WARNING"):
            response = await change()
            await self.services.settle()
        if response is not None:
            self.assertEqual(response.status, 200, await response.text())
        await self.arrives(part)

    async def test_a_removed_rule(self):
        _, path = await self.held_back_values()
        await self.told_after(lambda: self.user.call("DELETE", path), "its rule was removed")

    async def test_a_rule_switched_off(self):
        _, path = await self.held_back_values()
        body = {"name": "n", "enabled": False, "actions": {"self_clean": True},
                "trigger": {"type": "time", "at": "07:00", "days": ALL_DAYS}}
        await self.told_after(lambda: self.user.call("PATCH", path, body), "its rule was changed or switched off")

    async def test_a_new_time_zone(self):
        await self.held_back_values()

        async def move():
            await self.patch_account(timezone="America/Chicago")

        await self.told_after(move, "your time zone or place changed")

    async def test_a_cancelled_value(self):
        unit, _ = await self.held_back_values()
        path = f"/api/v1/dongles/{unit.ref}/automation-pending/target"
        await self.told_after(lambda: self.user.call("DELETE", path), "target was cancelled")

    async def test_a_cancelled_clean(self):
        unit, _ = await self.cleaning_unit("AUX")
        self.failing()
        path = f"/api/v1/dongles/{unit.ref}/automation-pending/self_clean"
        await self.told_after(lambda: self.user.call("DELETE", path), "the clean was cancelled")


class Bookkeeping(PushOnly):
    async def failed_notice(self, event="e"):
        _, ref = await self.dongle(self.user)
        self.statuses = [503]
        with self.assertLogs("msbweb.webpush", "WARNING"):
            note = await data.add_outbox(self.db, self.user.id, ref, event, "hello", None, int(self.clock()))
            self.notifier.entry(note)
            await self.services.settle()
        number = note["id"]
        self.notifier._mail_counted.add(number)
        return number

    def known(self):
        return set(self.notifier._retry) | self.notifier._counted | self.notifier._mail_counted

    async def test_the_hourly_purge_forgets_what_it_removed(self):
        number = await self.failed_notice()
        self.assertEqual(self.known(), {number})
        await security.purge(self.db, now=time.time() + 400 * data.DAY)
        self.assertEqual(await data.outbox(self.db), [])
        task = asyncio.create_task(self.services.purge_hourly())
        try:
            for _ in range(500):
                if not self.known():
                    break
                await asyncio.sleep(0.01)
        finally:
            task.cancel()
        self.assertEqual(self.known(), set())

    async def test_what_waits_or_is_being_delivered_is_kept(self):
        waiting = await self.failed_notice()
        gone = await self.failed_notice("f")
        active = await self.failed_notice("g")
        self.notifier._busy.add(active)
        await self.db.execute("DELETE FROM notice_outbox WHERE id IN (%s, %s)", (gone, active))
        await self.notifier.reconcile()
        self.assertEqual(self.known(), {waiting, active})

    async def test_a_notice_that_came_while_the_entries_were_read_is_kept(self):
        first = await self.failed_notice()
        real = self.db.fetch

        async def fetch(*args):
            rows = await real(*args)
            self.notifier._retry[first + 100] = (1, 0)
            return rows

        with mock.patch.object(self.db, "fetch", fetch):
            await self.notifier.reconcile()
        self.assertEqual(self.known(), {first, first + 100})


if __name__ == "__main__":
    unittest.main()
