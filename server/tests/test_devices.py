# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Moves, limits, removal, blocks and reconciling, with a broker in memory."""
import asyncio
import time
import unittest

from tests import dbfixture, fakebroker
from msbweb import data, devices, limits, locks
from msbweb.broker import BrokerError

LOGIN = "ab" * 16


class Life(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.fx = await dbfixture.Fixture().start()
        self.db = self.fx.db
        self.broker = fakebroker.FakeBroker()
        await self.broker.start()
        self.devices = self.make()
        self.a = await self.fx.account("alice")
        self.b = await self.fx.account("bob")

    def make(self):
        made = devices.Devices(self.db, self.broker)
        made.unlink_wait = 0.05
        made.refuse_claims = lambda account_id: None
        self.removed = []

        async def removed(account_id, ref):
            self.removed.append((account_id, ref))

        made.removed_listeners.append(removed)
        return made

    async def asyncTearDown(self):
        for timer in self.devices._timers.values():
            timer.cancel()
        await self.fx.stop()

    async def add(self, account_id, login=LOGIN, secret="s1"):
        async with locks.account(account_id):
            return await self.devices.move_and_add(login, secret, account_id)

    async def refused_for_bob(self, ref):
        """Bob's new line changes nothing: no broker request, the row as it was, nobody told."""
        before = await data.dongle_any_state(self.db, self.a, ref)
        clients, calls = dict(self.broker.clients[LOGIN]), len(self.broker.calls)
        with self.assertRaises(devices.LinkedElsewhere):
            await self.add(self.b, secret="stolen")
        self.assertEqual(await data.dongle_any_state(self.db, self.a, ref), before)
        self.assertEqual(self.broker.clients[LOGIN], clients)
        self.assertEqual(len(self.broker.calls), calls)
        self.assertEqual(self.removed, [])

    async def test_a_linked_dongle_does_not_move(self):
        ref = await self.add(self.a)
        await data.rename_dongle(self.db, self.a, ref, "Alice's room")
        await self.refused_for_bob(ref)

    async def test_a_dongle_that_needs_a_key_does_not_move(self):
        ref = await self.add(self.a)
        await data.set_dongle_state(self.db, self.a, ref, "needs_key")
        await self.refused_for_bob(ref)

    async def test_a_disabled_owners_dongle_does_not_move(self):
        ref = await self.add(self.a)
        await self.devices.disable_account(self.a)
        await self.refused_for_bob(ref)

    async def test_a_released_dongle_can_be_added_by_another(self):
        ref = await self.add(self.a)
        await self.devices.remove(self.a, ref)
        other = await self.add(self.b, secret="s2")
        self.assertEqual((await data.dongle(self.db, self.b, other)).state, "linked")

    async def test_unfinished_leftovers_of_another_account_do_not_refuse(self):
        for number, state in enumerate(("adding", "removing")):
            login = f"{number:032x}"
            await self.fx.dongle(self.a, state=state, login=login)
            ref = await self.add(self.b, login=login)
            self.assertEqual((await data.dongle(self.db, self.b, ref)).state, "linked", state)

    async def test_same_account_keeps_the_row_and_the_client(self):
        ref = await self.add(self.a)
        await self.devices.block(LOGIN)
        calls = len(self.broker.calls)
        self.assertEqual(await self.add(self.a, secret="s2"), ref)
        self.assertEqual([c for c, _ in self.broker.calls[calls:]], ["password", "enable"])
        self.assertEqual(self.broker.clients[LOGIN], {"password": "s2", "enabled": True})
        row = await data.dongle(self.db, self.a, ref)
        self.assertEqual((row.blocked(), row.prev_block, row.last_block), (False, None, None))
        self.assertEqual(self.removed, [])

    async def test_a_client_that_is_gone_is_made_anew(self):
        ref = await self.add(self.a)
        del self.broker.clients[LOGIN]
        again = await self.add(self.a, secret="s2")
        self.assertEqual(again, ref)                    # the reference stays, and with it the rules
        self.assertEqual(self.broker.clients[LOGIN], {"password": "s2", "enabled": True})
        self.assertEqual((await data.dongle(self.db, self.a, ref)).state, "linked")

    async def with_rule(self):
        ref = await self.add(self.a)
        await data.add_automation(self.db, self.a, ref, {
            "name": "off", "enabled": True, "trigger": {"type": "filter"}, "only_if": {}, "actions": {},
            "notify": {"on": True}})
        return ref

    async def rules(self, ref):
        return [r["name"] for r in await data.automations(self.db, self.a, ref)]

    async def test_linking_again_keeps_the_rules(self):
        ref = await self.with_rule()
        del self.broker.clients[LOGIN]
        self.assertEqual(await self.add(self.a, secret="s2"), ref)
        self.assertEqual(await self.rules(ref), ["off"])

    async def test_a_cut_while_linking_again_leaves_the_rules(self):
        ref = await self.with_rule()
        del self.broker.clients[LOGIN]
        self.broker.failing_calls = {"add"}
        with self.assertRaises(BrokerError):
            await self.add(self.a, secret="s2")
        self.assertEqual((await data.dongle_any_state(self.db, self.a, ref)).state, "needs_key")
        self.assertEqual(await self.rules(ref), ["off"])
        self.broker.failing_calls = set()
        self.devices = self.make()                      # the server started again
        self.assertEqual(await self.add(self.a, secret="s3"), ref)
        self.assertEqual(await self.rules(ref), ["off"])

    async def test_removing_the_dongle_or_the_account_removes_the_rules(self):
        ref = await self.with_rule()
        await self.devices.remove(self.a, ref)
        self.assertEqual(await self.db.fetch("SELECT id FROM automations"), [])
        await self.with_rule()
        await self.devices.delete_account(self.a)
        self.assertEqual(await self.db.fetch("SELECT id FROM automations"), [])

    async def test_a_broker_that_is_away_removes_nothing(self):
        ref = await self.add(self.a)
        self.broker.connected.clear()
        # Another account's line is refused before the broker is looked at.
        for account, secret, refusal in ((self.a, "s2", BrokerError), (self.b, "s3", devices.LinkedElsewhere)):
            with self.assertRaises(refusal):
                await self.add(account, secret=secret)
            row = await data.dongle(self.db, self.a, ref)
            self.assertEqual(row.state, "linked")
            self.assertEqual(self.broker.clients[LOGIN]["password"], "s1")
        self.assertEqual(self.removed, [])

    async def test_limits_change_nothing(self):
        for _ in range(limits.number("dongles_per_account")):
            await self.fx.dongle(self.b)
        calls = len(self.broker.calls)
        with self.assertRaises(devices.TooMany):
            await self.add(self.b, secret="s2")
        self.assertEqual(len(self.broker.calls), calls)
        await self.add(self.a)
        old = limits.LIMITS["dongles_per_server"]
        limits.LIMITS["dongles_per_server"] = ("max", 21)
        try:
            with self.assertRaises(devices.TooMany):
                await self.add(self.a, login="cd" * 16)
            await self.add(self.a, secret="s9")   # a new key adds nothing to the server's total
        finally:
            limits.LIMITS["dongles_per_server"] = old

    async def test_old_owner_steps_and_another_accounts_line(self):
        for name in ("remove", "disable", "delete"):
            with self.subTest(step=name):
                old = await self.fx.account(f"old-{name}")
                login = f"{len(self.broker.calls):032x}"
                ref = await self.add(old, login=login)
                step = {"remove": lambda: self.devices.remove(old, ref),
                        "disable": lambda: self.devices.disable_account(old),
                        "delete": lambda: self.devices.delete_account(old)}[name]
                self.broker.delay = 0.02
                one = asyncio.create_task(step())
                await asyncio.sleep(0.01)
                try:
                    await self.add(self.b, login, "s2")
                    moved = True
                except devices.LinkedElsewhere:
                    moved = False
                await one
                self.broker.delay = 0
                row = await self.devices.row_by_login(login)
                if moved:   # only once the old owner's row was gone
                    self.assertNotEqual(name, "disable")
                    self.assertEqual((row.account_id, self.broker.clients[login]["password"]), (self.b, "s2"))
                else:
                    self.assertNotEqual(self.broker.clients.get(login, {}).get("password"), "s2")

    async def test_reconcile_from_each_half_state(self):
        removing, _ = await self.fx.dongle(self.a, state="removing")
        adding, _ = await self.fx.dongle(self.a, state="adding")
        lost, lost_ref = await self.fx.dongle(self.a)
        kept, _ = await self.fx.dongle(self.a)
        for login in (removing, adding, kept, "ee" * 16):
            await self.broker.add_dongle(login, "x")
        self.broker.roles.add("d-" + "ff" * 16)
        await self.devices.reconcile()
        self.assertEqual(set(self.broker.clients), {kept})
        self.assertEqual(self.broker.roles, {"d-" + kept})
        self.assertIsNone(await self.devices.row_by_login(removing))
        self.assertIsNone(await self.devices.row_by_login(adding))
        self.assertEqual((await data.dongle(self.db, self.a, lost_ref)).state, "needs_key")

    async def test_enable_leaves_a_blocked_dongle_disabled(self):
        ref = await self.add(self.a)
        await self.devices.block(LOGIN)
        await self.devices.disable_account(self.a)
        await self.devices.enable_account(self.a)
        self.assertFalse(self.broker.clients[LOGIN]["enabled"])
        self.assertTrue(await self.devices.unblock(self.a, ref))
        self.assertTrue(self.broker.clients[LOGIN]["enabled"])
        self.assertFalse(await self.devices.unblock(self.a, ref))

    async def test_third_block_stands_and_survives_a_restart(self):
        ref = await self.add(self.a)
        for turn in range(3):
            await self.devices.block(LOGIN)
            row = await data.dongle(self.db, self.a, ref)
            self.assertEqual(row.standing_block, turn == 2, turn)
            if turn < 2:
                self.assertAlmostEqual(row.blocked_until - time.time(), 900, delta=5)
                await self.db.execute("UPDATE devices SET blocked_until = %s", (int(time.time()) - 1,))
                await self.broker.enable(LOGIN)
        again = self.make()
        await again.resume_blocks()
        await again.reconcile()
        self.assertTrue((await data.dongle(self.db, self.a, ref)).blocked())
        self.assertFalse(self.broker.clients[LOGIN]["enabled"])
        self.assertEqual(again._timers, {})

    async def test_reconcile_waits_for_database_and_broker(self):
        broker = fakebroker.FakeBroker(connected=False)
        await broker.start()
        good = self.db._settings.db_socket
        await self.db.close()
        self.db._settings.db_socket = good + ".missing"
        task = asyncio.create_task(devices.Devices(self.db, broker).reconcile(wait=0.1))
        await asyncio.sleep(1.5)
        self.assertFalse(task.done())
        self.db._settings.db_socket = good
        await asyncio.sleep(1.5)
        self.assertFalse(task.done())
        broker.come_up()
        await asyncio.wait_for(task, 40)


if __name__ == "__main__":
    unittest.main()
