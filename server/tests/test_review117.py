# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Regression tests for the findings of the 117th review of the server."""
import asyncio
import shutil
import subprocess
import unittest
from unittest import mock

import pymysql

from tests import SERVER
from tests.autohelper import AutoCase, stamp
from tests.test_notify import AUTH, ENDPOINT, UA_PUBLIC
from msbweb import data, messages

OFF = {"power": False}


def gone():
    return pymysql.err.OperationalError(2013, "the connection was lost")


class Confirmation(AutoCase):
    async def sent(self):
        unit = await self.unit()
        unit.applies = False
        number = await self.rule(unit, at="07:00", actions={"target": 22})
        await self.at(4, 7)
        self.assertEqual(unit.commands, [{"target": 22}])
        return unit, number

    async def test_a_failed_number_is_not_done_although_a_newer_command_cleared_the_name(self):
        unit, number = await self.sent()
        await unit.report(cmd_seq=unit.seq + 1, target=26, error_keys=[], error_seq={"target": unit.seq})
        await self.step(1)
        self.assertEqual(await self.held(unit), {"target": 22})
        self.assertNotEqual((await self.held(unit, number))["last_result"], "done")
        # Its number confirms nothing later either, whatever the field holds by then.
        await unit.report(cmd_seq=unit.seq + 2, error_seq={"target": unit.seq + 2})
        await self.step(1)
        self.assertEqual(await self.held(unit), {"target": 22})
        await unit.report(target=22)                    # the value itself still does
        await self.step(1)
        self.assertEqual(await self.held(unit), {})

    async def test_outside_the_window_of_256_numbers_confirms_nothing(self):
        unit, _ = await self.sent()
        await unit.report(cmd_seq=unit.seq + 256)
        await self.step(1)
        self.assertEqual(await self.held(unit), {"target": 22})
        await unit.report(cmd_seq=unit.seq + 255)
        await self.step(1)
        self.assertEqual(await self.held(unit), {})


class ZoneAndAStop(AutoCase):
    async def test_a_stop_after_the_zone_was_stored_sends_no_old_action(self):
        unit = await self.unit()
        number = await self.rule(unit, at="07:00", actions=OFF)
        await unit.offline()
        await self.at(4, 7)
        self.assertEqual(await self.held(unit), OFF)
        with mock.patch.object(data, "delete_pending_of_rule", side_effect=gone()):
            response = await self.user.call("PATCH", "/api/v1/automation-settings",
                                            {"timezone": "America/Los_Angeles"})
            self.assertNotEqual(response.status, 200)
        self.engine = self.make_engine()
        await self.engine.refresh()
        await unit.online()
        await self.step()
        self.assertEqual(unit.commands, [])
        self.assertEqual(await self.held(unit), {})
        rule = await self.held(unit, number)
        self.assertEqual((rule["next_due"], rule["recompute_from"]), (stamp(5, 10), None))     # the 4th has fired already


class RemovedPush(AutoCase):
    async def subscribe(self, **more):
        return await self.user.call("POST", "/api/v1/push/subscriptions",
                                    {"endpoint": ENDPOINT, "p256dh": UA_PUBLIC, "auth": AUTH, **more})

    async def test_a_removed_device_needs_a_new_leave(self):
        response = await self.subscribe(enroll=True)
        number = (await response.json())["id"]
        self.assertEqual((await self.subscribe()).status, 200)                  # a visit renews
        removed = await self.user.call("DELETE", "/api/v1/push/subscriptions", {"id": number})
        self.assertEqual(removed.status, 200)
        self.assertEqual((await self.subscribe()).status, 410)
        self.assertEqual(await data.push_subscriptions(self.db, self.user.id), [])
        self.assertEqual((await self.subscribe(enroll=True)).status, 200)       # "Allow on this device"
        self.assertEqual((await self.subscribe()).status, 200)
        self.assertEqual(len(await data.push_subscriptions(self.db, self.user.id)), 1)


class FilterAndAFailure(AutoCase):
    async def test_the_reminder_is_finished_later_and_no_rule_fires_twice(self):
        unit = await self.unit(online=False)
        await data.set_dongle_settings(self.db, self.user.id, unit.ref, filter_hours=20)
        first = await self.rule(unit, name="a", trigger={"type": "filter"}, notify={"on": True, "text": "one"})
        second = await self.rule(unit, name="b", trigger={"type": "filter"}, notify={"on": True, "text": "two"})
        await data.set_dongle_settings(self.db, self.user.id, unit.ref, run_seconds=20 * 3600)
        real = data.automation

        async def failing(db, account_id, ref, rule_id):
            if rule_id == second:
                raise gone()
            return await real(db, account_id, ref, rule_id)

        with mock.patch.object(data, "automation", failing):
            with self.assertRaises(pymysql.err.OperationalError):
                await self.engine._filter(self.user.id, unit.ref)
        self.assertEqual([n[1] for n in self.notices.sent], ["one"])
        self.engine = self.make_engine()                # also after a restart
        await self.step(1)
        await self.step(1)
        self.assertEqual([n[1] for n in self.notices.sent], ["one", "two"])
        self.assertIsNotNone((await self.held(unit, first))["last_fired"])
        self.assertIsNotNone((await self.held(unit, second))["last_fired"])


class ResetWhileStoring(AutoCase):
    async def test_no_negative_rest_and_the_new_count_starts_at_the_reset(self):
        unit = await self.unit()
        self.clock.now += 60
        await unit.report()
        entered, release = asyncio.Event(), asyncio.Event()
        real = data.add_run_seconds

        async def slow(*args):
            entered.set()
            await release.wait()
            await real(*args)

        with mock.patch.object(data, "add_run_seconds", slow):
            saving = asyncio.create_task(self.engine.save_run_hours())
            await entered.wait()
            reset = asyncio.create_task(self.user.call("POST", f"/api/v1/dongles/{unit.ref}/filter-reset"))
            await asyncio.sleep(0.3)
            release.set()
            await saving
            self.assertEqual((await reset).status, 200)
        self.assertGreaterEqual(self.engine._run.get(unit.ref, 0), 0)
        held = await data.dongle_settings(self.db, self.user.id, unit.ref)
        self.assertEqual(held["run_seconds"], 0)
        self.clock.now += 30
        await self.engine.reset_filter(self.user.id, unit.ref)
        self.clock.now += 30
        await unit.report()
        self.assertEqual(self.engine._run[unit.ref], 30)


class ReorderAndAFailure(AutoCase):
    async def test_all_positions_or_none(self):
        unit = await self.unit()
        first = await self.rule(unit, at="07:00", actions=OFF)
        second = await self.rule(unit, at="08:00", actions=OFF)
        real, calls = data.set_rule_position, []

        async def failing(*args):
            calls.append(1)
            if len(calls) == 2:
                raise gone()
            return await real(*args)

        with mock.patch.object(data, "set_rule_position", failing):
            response = await self.user.call("PUT", f"/api/v1/dongles/{unit.ref}/automations/order",
                                            {"ids": [second, first]})
        self.assertNotEqual(response.status, 200)
        self.assertEqual([r["id"] for r in await data.automations(self.db, self.user.id, unit.ref)], [first, second])


class PresenceAndAFullQueue(AutoCase):
    async def online_now(self, unit):
        return self.services.store.online(await data.dongle(self.db, self.user.id, unit.ref))

    async def test_an_offline_is_not_dropped(self):
        unit = await self.unit()
        with mock.patch.object(messages, "QUEUE_MAX", 0):
            await unit.offline()
        self.assertFalse(await self.online_now(unit))

    async def test_one_entry_a_dongle_keeps_the_order_and_the_break(self):
        unit = await self.unit()
        before = self.engine._connection[unit.ref]
        with mock.patch.object(messages, "QUEUE_MAX", 0):
            for value in (b"1", b"0", b"1", b"0", b"1"):
                unit.send("online", value)
            self.assertEqual(self.services.store.queued(), 1)
            await self.services.store.drain()
        self.assertTrue(await self.online_now(unit))
        self.assertEqual(self.engine._connection[unit.ref], before + 2)


class Repository(unittest.TestCase):
    ROOT = SERVER.parent

    def test_ci_runs_the_server_tests(self):
        text = (self.ROOT / ".github" / "workflows" / "ci.yml").read_text(encoding="utf-8")
        for part in ("server-tests:", "brew install mariadb mosquitto", "mariadb-install-db",
                     "unittest discover -s tests", "node server/tests/check_pages.js"):
            self.assertIn(part, text)

    def test_deployment_files_are_ignored(self):
        if not shutil.which("git") or not (self.ROOT / ".git").exists():
            self.skipTest("not a git checkout")
        for name in ("web.env", "server/x/web.env", "dynamic-security.json", "server/x/dynamic-security.json"):
            # --no-index: by the rules alone; the clone's own exclude file does not travel.
            found = subprocess.run(["git", "-C", str(self.ROOT), "check-ignore", "--no-index", "-v", name],
                                   capture_output=True, text=True).stdout
            self.assertTrue(found.startswith(".gitignore:"), name)


if __name__ == "__main__":
    unittest.main()
