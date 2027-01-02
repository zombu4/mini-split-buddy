# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Regression tests for the findings of the 120th review of the server."""
import asyncio
import hashlib
import time
import unittest
from unittest import mock

import pymysql

from tests import SERVER, dbfixture, test_indoor_fan as indoor
from tests.apphelper import ORIGIN, PASSWORD, User
from tests.autohelper import AutoCase, stamp
from tests.test_notify import AUTH, ENDPOINT, UA_PUBLIC
from msbweb import api, data, locks, messages, security, totp

OFF = {"power": False}
ON = {"power": True}
LOG = "msbweb.automations"


def gone():
    return pymysql.err.OperationalError(2013, "the connection was lost")


class Push(AutoCase):
    async def subscribe(self, user=None, endpoint=ENDPOINT, **more):
        return await (user or self.user).call("POST", "/api/v1/push/subscriptions",
                                              {"endpoint": endpoint, "p256dh": UA_PUBLIC, "auth": AUTH, **more})

    async def held_subscriptions(self, account_id=None):
        return await data.push_subscriptions(self.db, account_id or self.user.id)

    async def sign_in_again(self):
        response = await self.client.post("/api/v1/session", json={"user": "alice", "password": PASSWORD},
                                          headers={"Origin": ORIGIN})
        document = await response.json()
        cookie = response.cookies[api.COOKIE].value
        self.client.session.cookie_jar.clear()
        return User(self.client, "alice", self.user.id, cookie, document["csrf"])

    async def test_a_visit_creates_nothing(self):
        """A device removed before there was any record of removals: its next visit does not bring it back."""
        self.assertEqual((await self.subscribe()).status, 410)
        self.assertEqual(await self.held_subscriptions(), [])

    async def test_a_visit_moves_nothing_from_another_account(self):
        self.assertEqual((await self.subscribe(enroll=True)).status, 200)
        bob = await self.sign_in("bob")
        self.assertEqual((await self.subscribe(bob)).status, 409)
        self.assertEqual((len(await self.held_subscriptions()), await self.held_subscriptions(bob.id)), (1, []))
        self.assertEqual((await self.subscribe(bob, enroll=True)).status, 200)
        self.assertEqual(await self.held_subscriptions(), [])

    async def test_a_sign_in_that_ran_out_is_renewed_by_the_next_visit(self):
        number = (await (await self.subscribe(enroll=True)).json())["id"]
        await security.purge(self.db, now=time.time() + security.SESSION_LIFE + 1)
        self.assertEqual(await self.services.notifier.test(self.user.id), 0)
        again = await self.sign_in_again()
        response = await self.subscribe(again)
        self.assertEqual((response.status, (await response.json())["id"]), (200, number))

    async def test_a_device_whose_sign_in_ran_out_makes_room(self):
        for n in range(8):
            self.assertEqual((await self.subscribe(endpoint=f"{ENDPOINT}{n}", enroll=True)).status, 200)
        self.assertEqual((await self.subscribe(endpoint=f"{ENDPOINT}more", enroll=True)).status, 409)
        await self.db.execute("DELETE FROM sessions WHERE account_id = %s", (self.user.id,))
        again = await self.sign_in_again()
        self.assertEqual((await self.subscribe(again, endpoint=f"{ENDPOINT}more", enroll=True)).status, 200)
        self.assertEqual(len(await self.held_subscriptions()), 8)

    async def test_a_device_whose_sign_in_ran_out_makes_room_before_the_purge(self):
        for n in range(8):
            self.assertEqual((await self.subscribe(endpoint=f"{ENDPOINT}{n}", enroll=True)).status, 200)
        await self.db.execute("UPDATE sessions SET last_used = %s WHERE account_id = %s",
                              (int(time.time()) - security.SESSION_IDLE, self.user.id))
        again = await self.sign_in_again()
        self.assertEqual((await self.subscribe(again, endpoint=f"{ENDPOINT}more", enroll=True)).status, 200)
        self.assertEqual(len(await self.held_subscriptions()), 8)

    async def test_turning_the_second_factor_on_removes_the_other_sign_ins_devices(self):
        boss = await self.sign_in("boss", admin=True)
        await data.save_push(self.db, boss.id, security.token_hash("another device"),
                             hashlib.sha256(b"other").digest(), ENDPOINT + "other", UA_PUBLIC, AUTH, 1, enroll=True)
        self.assertEqual((await self.subscribe(boss, enroll=True)).status, 200)
        prefix = "/api/v1/admin/totp/"
        self.assertEqual((await boss.call("POST", prefix + "start", {"password": PASSWORD})).status, 200)
        secret, _ = self.services.totp_pending[boss.id]
        code = totp.code(secret, int(time.time()) // 30)
        self.assertEqual((await boss.call("POST", prefix + "confirm", {"code": code})).status, 200)
        self.assertEqual([s["endpoint"] for s in await self.held_subscriptions(boss.id)], [ENDPOINT])


class Outbox(AutoCase):
    def real_notices(self):
        """The app's own notifier instead of the recording one."""
        self.engine.notify = self.services.notifier

    async def website(self):
        """The texts of the notices on the website."""
        await self.services.settle()
        rows = await self.db.fetch("SELECT text FROM user_notices WHERE account_id = %s ORDER BY id", (self.user.id,))
        return [r["text"] for r in rows]

    async def filter_due(self):
        unit = await self.unit()                    # once online, so that what it can do is known
        await unit.offline()
        await data.set_dongle_settings(self.db, self.user.id, unit.ref, filter_hours=20, run_seconds=20 * 3600)
        return unit

    async def test_the_filter_reminder_survives_a_failure_before_the_notice(self):
        self.real_notices()
        unit = await self.filter_due()
        with mock.patch.object(data, "add_notice", side_effect=gone()), self.assertLogs("msbweb", "ERROR"):
            await self.engine._filter(self.user.id, unit.ref)
            self.assertEqual(await self.website(), [])
        self.engine = self.make_engine()            # also after a restart
        self.real_notices()
        await self.step(1)
        self.assertEqual(await self.website(), ["unit: The filter has run 20 hours: clean it."])
        await self.step(1)
        self.assertEqual(len(await self.website()), 1)

    async def test_the_reminder_is_stored_with_the_end_of_the_event(self):
        """A stop right after the event is consumed: nothing was handed to the notifier, and it is not lost."""
        unit = await self.filter_due()
        with mock.patch.object(self.notices, "entry", create=True), mock.patch.object(self.notices, "send"):
            await self.engine._filter(self.user.id, unit.ref)
        self.assertIsNone((await data.dongle_settings(self.db, self.user.id, unit.ref))["filter_event"])
        self.engine = self.make_engine()
        self.real_notices()
        await self.step(1)
        self.assertEqual(len(await self.website()), 1)

    async def test_a_rule_s_notice_survives_a_failure_after_the_firing(self):
        self.real_notices()
        unit = await self.unit()
        number = await self.rule(unit, at="07:00", notify={"on": True, "text": "seven"})
        with mock.patch.object(data, "add_notice", side_effect=gone()), self.assertLogs("msbweb", "ERROR"):
            await self.at(4, 7)
            self.assertEqual(await self.website(), [])
        self.assertIsNotNone((await self.held(unit, number))["last_fired"])
        await self.step(1)
        self.assertEqual(await self.website(), ["unit: seven"])
        await self.step(1)
        self.assertEqual(len(await self.website()), 1)

    async def reset(self, unit):
        return await self.user.call("POST", f"/api/v1/dongles/{unit.ref}/filter-reset")

    async def consumption_and(self, unit, change, observe=None):
        """Runs change() after the consumption has selected the event and before any rule has fired. Returns whether
        the change was done while the consumption was still held there, or what observe() saw then."""
        entered, release = asyncio.Event(), asyncio.Event()
        real = data.automations

        async def held(db, account_id, ref):
            rows = await real(db, account_id, ref)
            if not entered.is_set():
                entered.set()
                await release.wait()
            return rows

        with mock.patch.object(data, "automations", held):
            consuming = asyncio.create_task(self.engine._filter(self.user.id, unit.ref))
            await entered.wait()
            requested, real_lock = asyncio.Event(), locks.dongle

            def lock(ref):
                requested.set()
                return real_lock(ref)

            # Until the change asks for the dongle's lock, or is through without it.
            with mock.patch.object(locks, "dongle", lock):
                changing = asyncio.create_task(change())
                asking = asyncio.create_task(requested.wait())
                await asyncio.wait({asking, changing}, return_when=asyncio.FIRST_COMPLETED, timeout=10)
                asking.cancel()
                self.assertTrue(requested.is_set() or changing.done())
                overtook = await observe() if observe else changing.done()
            release.set()
            await consuming
            response = await changing
        self.assertEqual(response.status, 200, await response.text())
        return overtook

    async def test_a_reset_does_not_come_between_the_event_and_its_firing(self):
        unit = await self.filter_due()
        await self.rule(unit, trigger={"type": "filter"}, actions=ON)
        self.assertFalse(await self.consumption_and(unit, lambda: self.reset(unit)))

    async def test_a_change_of_the_filter_setting_waits_for_the_consumption(self):
        unit = await self.filter_due()
        await self.rule(unit, trigger={"type": "filter"}, actions=ON)
        path = f"/api/v1/dongles/{unit.ref}/automation-settings"

        async def stored():
            return (await data.dongle_settings(self.db, self.user.id, unit.ref))["filter_hours"]

        change = lambda: self.user.call("PATCH", path, {"filter_hours": None})
        self.assertEqual(await self.consumption_and(unit, change, stored), 20)      # not stored yet

    async def test_a_firing_of_an_event_that_is_gone_does_nothing(self):
        unit = await self.filter_due()
        number = await self.rule(unit, trigger={"type": "filter"}, actions=ON, notify={"on": True, "text": "f"})
        await data.mark_filter_due(self.db, self.user.id, unit.ref, int(self.clock()))
        event = (await data.dongle_settings(self.db, self.user.id, unit.ref))["filter_event"]
        rule = await self.held(unit, number)
        self.assertEqual((await self.reset(unit)).status, 200)
        async with self.engine.locked(unit.ref):
            await self.engine.fire(rule, event, event=event)
        self.assertEqual((await self.held(unit), self.notices.sent), ({}, []))
        self.assertIsNone((await self.held(unit, number))["last_fired"])


class TwoZoneChanges(AutoCase):
    async def test_the_later_change_is_not_lost_to_the_earlier_one(self):
        unit = await self.unit()
        number = await self.rule(unit, at="07:00", actions=OFF)
        entered, release = asyncio.Event(), asyncio.Event()
        real = self.engine._next_columns

        async def slow(*args):
            columns = await real(*args)
            if not entered.is_set():
                entered.set()
                await release.wait()
            return columns

        def change(zone):
            return asyncio.create_task(self.user.call("PATCH", "/api/v1/automation-settings", {"timezone": zone}))

        with mock.patch.object(self.engine, "_next_columns", slow):
            first = change("America/Chicago")
            await entered.wait()
            second = change("America/Los_Angeles")
            await asyncio.sleep(0.3)            # its zone and mark are stored, it waits for the dongle
            release.set()
            self.assertEqual([(await first).status, (await second).status], [200, 200])
        rule = await self.held(unit, number)
        seven = stamp(4, 10)                    # 07:00 in Los Angeles
        self.assertEqual((rule["next_due"], rule["recompute_from"]), (seven, None))


class FanObservation(AutoCase):
    watches, running, fan_unit = indoor.Watching.watches, indoor.Watching.running, indoor.Watching.fan_unit
    row, finish = indoor.Watching.row, indoor.Watching.finish

    async def test_a_deletion_that_fails_keeps_the_observation(self):
        unit, number = await self.running()
        path = f"/api/v1/dongles/{unit.ref}/automations/{number}"
        with mock.patch.object(data, "delete_pending_of_rule", side_effect=gone()):
            self.assertNotEqual((await self.user.call("PATCH", path, {"enabled": False})).status, 200)
        with mock.patch.object(data, "delete_automation", side_effect=gone()):
            self.assertNotEqual((await self.user.call("DELETE", path)).status, 200)
        self.assertIn(unit.ref, self.engine._fan)
        self.assertIn(unit.ref, self.services.store._kept)
        self.assertEqual((await self.user.call("DELETE", path)).status, 200)
        self.assertNotIn(unit.ref, self.engine._fan)
        self.assertNotIn(unit.ref, self.services.store._kept)

    async def test_a_missing_observation_is_taken_up_again(self):
        unit, _ = await self.running()
        self.engine._fan.clear()
        self.services.store._kept.clear()
        await unit.report()
        await self.step(1)
        self.assertIn(unit.ref, self.engine._fan)
        self.assertIn(unit.ref, self.services.store._kept)

    async def lines(self, logged, unit):
        return [line.split(f"{unit.ref}: ", 1)[1] for line in logged.output if "indoor_fan" in line]

    async def test_a_reading_from_memory_keeps_the_time_it_came(self):
        unit, _ = await self.running()
        self.engine._fan.clear()
        self.clock.now += 20
        await self.engine._observe_fan(self.user.id, await data.dongle(self.db, self.user.id, unit.ref))
        with self.assertLogs(LOG, "INFO") as logged:
            await unit.offline()
        self.assertEqual(await self.lines(logged, unit), ["indoor_fan disconnected, last sample 5 (21 s ago)"])

    async def summary(self, unit, before_end=0):
        self.clock.now += before_end
        with self.assertLogs(LOG, "INFO") as logged:
            await self.finish(unit)
        return next(line for line in await self.lines(logged, unit) if "summary" in line)

    async def test_a_result_with_a_gap_is_called_inconclusive(self):
        unit, _ = await self.running()
        self.assertTrue((await self.summary(unit, before_end=120)).endswith("gaps 1, inconclusive"))

    async def test_a_result_without_a_gap_is_not(self):
        unit, _ = await self.running()
        self.assertTrue((await self.summary(unit, before_end=5)).endswith("disconnects 0, gaps 0"))

    async def test_a_restart_during_the_clean_is_a_gap(self):
        unit, _ = await self.running()
        self.services.store._kept.clear()
        self.engine = self.make_engine()
        await self.engine.refresh()
        await unit.report()
        self.assertTrue((await self.summary(unit)).endswith("inconclusive"))


class PresenceAcrossLogins(AutoCase):
    async def test_an_offline_of_a_former_login_is_not_taken_for_one_of_the_new(self):
        unit = await self.unit()
        before = self.engine._connection[unit.ref]
        with mock.patch.object(messages, "QUEUE_MAX", 0):
            unit.send("online", b"0")
            self.services.store.credentials_changed(unit.login)
            unit.send("online", b"1")
            await self.services.store.drain()
        self.assertEqual(self.engine._connection[unit.ref], before + 1)


class Schema008(AutoCase):
    async def test_a_schema_7_database_keeps_its_subscriptions_and_the_step_repeats(self):
        response = await self.user.call("POST", "/api/v1/push/subscriptions",
                                        {"endpoint": ENDPOINT, "p256dh": UA_PUBLIC, "auth": AUTH, "enroll": True})
        self.assertEqual(response.status, 200)
        before = await data.push_subscriptions(self.db, self.user.id)
        text = (SERVER / "schema" / "008.sql").read_text(encoding="utf-8")
        async with self.fx.admin.cursor() as cursor:
            for statement in ("DROP TABLE notice_outbox", "ALTER TABLE automations DROP COLUMN recompute_from",
                              "ALTER TABLE automations DROP COLUMN recompute_rev",
                              "ALTER TABLE automations DROP COLUMN filter_event",
                              "ALTER TABLE dongle_settings DROP COLUMN filter_event"):
                await cursor.execute(statement)
            for _ in range(2):
                await cursor.execute("DELETE FROM schema_version WHERE version = 8")
                for statement in dbfixture.statements(text):
                    await cursor.execute(statement)
        self.assertEqual(await data.push_subscriptions(self.db, self.user.id), before)
        self.assertEqual(await self.db.fetch("SELECT * FROM notice_outbox"), [])

    async def test_the_sweeps_use_the_indexes_of_their_marks(self):
        unit = await self.unit(online=False)
        async with self.db.transaction() as tx:
            for n in range(600):
                await tx.execute("INSERT INTO automations (account_id, ref, name, body, recompute_from) "
                                 "VALUES (%s, %s, 'n', '{}', %s)", (self.user.id, unit.ref, 1 if n == 0 else None))
            for n in range(600):
                ref = "%016x" % n
                await tx.execute("INSERT INTO devices (id, ref, account_id, state, name, created) "
                                 "VALUES (UNHEX(%s), %s, %s, 'linked', 'd', 1)", ("%032x" % n, ref, self.user.id))
                await tx.execute("INSERT INTO dongle_settings (ref, filter_event) VALUES (%s, %s)",
                                 (ref, 1 if n == 0 else None))
        await self.db.fetch("ANALYZE TABLE automations, dongle_settings, devices")
        plan = await self.db.fetch("EXPLAIN SELECT DISTINCT ref, account_id FROM automations "
                                   "WHERE recompute_from IS NOT NULL")
        self.assertEqual([p["key"] for p in plan], ["recompute_from"])
        plan = await self.db.fetch("EXPLAIN SELECT s.ref, d.account_id FROM dongle_settings s JOIN devices d "
                                   "ON d.ref = s.ref WHERE s.filter_event IS NOT NULL")
        self.assertEqual({p["table"]: p["key"] for p in plan}["s"], "filter_event")


if __name__ == "__main__":
    unittest.main()
