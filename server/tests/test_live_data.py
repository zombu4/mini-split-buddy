# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Dongle messages, commands and pushes, with a broker in memory and recording sockets."""
import asyncio
import json
import unittest

from tests import dbfixture, fakebroker
from msbweb import commands, data, devices, messages, sockets


class Socket:
    def __init__(self):
        self.sent, self.closed = [], False

    async def send_json(self, value):
        self.sent.append(value)

    async def close(self):
        self.closed = True


class Live(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.fx = await dbfixture.Fixture().start()
        self.db = self.fx.db
        self.broker = fakebroker.FakeBroker()
        await self.broker.start()
        self.devices = devices.Devices(self.db, self.broker)
        self.devices.unlink_wait = 0
        self.now = 1000.0
        self.store = messages.Store(self.db, self.broker, self.devices, clock=lambda: self.now)
        self.commands = commands.Commands(self.db, self.broker, self.store)
        self.hub = sockets.Hub(self.db, self.store)
        self.store.commands, self.store.hub = self.commands, self.hub
        self.devices.forget_listeners += [self.store.forget, self.commands.offline]
        self.devices.removed_listeners.append(self.hub.removed)
        self.store.hello_interval = 0
        self.a = await self.fx.account("alice")
        self.b = await self.fx.account("bob")
        self.login_a, self.ref_a = await self.fx.dongle(self.a)
        self.login_b, self.ref_b = await self.fx.dongle(self.b)
        for login in (self.login_a, self.login_b):
            await self.broker.add_dongle(login, "x")
        self.store.start()
        await asyncio.sleep(0.2)
        self.broker.published.clear()

    async def asyncTearDown(self):
        await self.store.stop()
        await self.fx.stop()

    async def up(self, login, kind, payload):
        if not isinstance(payload, bytes):
            payload = json.dumps(payload).encode()
        self.broker.deliver(f"msb/d/{login}/up/{kind}", payload)
        await self.store.drain()
        await self.hub.settle()

    def downs(self, login, kind):
        return [json.loads(p) for t, p in self.broker.published if t == f"msb/d/{login}/down/{kind}"]

    async def row(self, account, ref):
        return await data.dongle(self.db, account, ref)

    async def test_online_and_hello_publish_link_and_watch(self):
        ws = Socket()
        await self.hub.attach(ws, self.a)
        await self.up(self.login_a, "online", b"1")
        self.assertEqual(self.downs(self.login_a, "link"), [{"account": "alice"}])
        self.assertEqual(self.downs(self.login_a, "watch"), [])
        await self.hub.watch(ws, self.ref_a)
        await self.up(self.login_a, "hello", {"proto": 1, "fw": "2.5.0", "name": "den"})
        self.assertEqual(self.downs(self.login_a, "watch")[-1], {"watch": 60})
        count = len(self.downs(self.login_a, "watch"))
        await self.store.watch_once()
        self.assertEqual(len(self.downs(self.login_a, "watch")), count + 1)
        self.assertEqual(messages.WATCH_REPEAT, 30)
        self.assertEqual((await self.row(self.a, self.ref_a)).firmware, "2.5.0")

    async def test_only_rows_that_are_linked_or_adding(self):
        await data.set_dongle_state(self.db, self.a, self.ref_a, "removing")
        await self.up(self.login_a, "state", {"room": 20})
        await self.up("ee" * 16, "state", {"room": 20})
        self.assertEqual(self.store._states, {})

    async def test_reconnect_says_hello_to_every_dongle(self):
        self.assertEqual(messages.HELLO_PER_SECOND, 10)
        await self.store.hello_all()
        self.assertEqual(self.downs(self.login_a, "hello"), [{}])
        self.assertEqual(self.downs(self.login_b, "hello"), [{}])

    async def test_rate_limits(self):
        for n in range(160):
            await self.up(self.login_a, "state", {"n": n})
        self.assertEqual(self.store._states[self.login_a], {"n": 149})
        for n in range(440):
            self.broker.deliver(f"msb/d/{self.login_a}/up/state", b"{}")
        await asyncio.sleep(0.5)
        self.assertFalse(self.broker.clients[self.login_a]["enabled"])
        row = await self.row(self.a, self.ref_a)
        self.assertAlmostEqual(row.blocked_until - row.last_block, 900, delta=2)
        self.now += 60
        await self.up(self.login_a, "state", {"n": 1000})
        self.assertEqual(self.store._states[self.login_a], {"n": 1000})

    async def command(self, fields, account=None, ref=None):
        task = asyncio.create_task(self.commands.send(account or self.a, ref or self.ref_a, fields))
        await asyncio.sleep(0.2)
        return task

    async def test_command_and_result(self):
        await self.up(self.login_a, "online", b"1")
        task = await self.command({"mode": "cool"})
        sent = self.downs(self.login_a, "cmd")[-1]
        self.assertRegex(sent["ref"], r"^[0-9a-f]{16}$")
        self.assertEqual(sent["mode"], "cool")
        await self.up(self.login_b, "result", {"ref": sent["ref"], "status": 200, "seq": 1})
        self.assertFalse(task.done())
        await self.up(self.login_a, "result", {"ref": sent["ref"], "status": 200, "seq": 7})
        self.assertEqual(await task, (200, {"queued": True, "seq": 7}))

    async def test_command_refusals(self):
        self.assertEqual(await self.commands.send(self.a, self.ref_a, {"mode": "cool"}), (409, {"error": "offline"}))
        await self.up(self.login_a, "online", b"1")
        self.commands.timeout = 0.3
        self.assertEqual(await self.commands.send(self.a, self.ref_a, {"mode": "cool"}),
                         (504, {"error": "no answer"}))
        self.commands.timeout = 10
        task = await self.command({"mode": "cool"})
        await self.up(self.login_a, "online", b"0")
        self.assertEqual(await task, (504, {"error": "no answer"}))
        await self.up(self.login_a, "online", b"1")
        self.assertEqual((await self.commands.send(self.a, self.ref_a, {"x": "y" * 400}))[0], 413)
        self.assertEqual((await self.commands.send(self.a, self.ref_a, {"ref": "1"}))[0], 400)
        self.assertEqual((await self.commands.send(self.a, self.ref_b, {"mode": "cool"}))[0], 404)

    async def test_command_limit(self):
        await self.up(self.login_a, "online", b"1")
        self.commands.timeout = 0.01
        answers = [(await self.commands.send(self.a, self.ref_a, {"mode": "off"}))[0] for _ in range(11)]
        self.assertEqual(answers[:10], [504] * 10)
        self.assertEqual(answers[10], 429)

    async def test_push_checks_ownership_each_time(self):
        ws = Socket()
        await self.hub.attach(ws, self.a)
        self.assertFalse(await self.hub.watch(ws, self.ref_b))
        self.assertTrue(await self.hub.watch(ws, self.ref_a))
        await self.up(self.login_a, "state", {"room": 21})
        self.assertIn({"type": "state", "dongle": self.ref_a, "data": {"room": 21}}, ws.sent)
        await self.db.execute("UPDATE devices SET account_id = %s WHERE ref = %s", (self.b, self.ref_a))
        ws.sent.clear()
        await self.up(self.login_a, "state", {"room": 22})
        self.assertEqual(ws.sent, [])

    async def test_ninth_socket_closes_the_oldest(self):
        opened = [Socket() for _ in range(9)]
        for ws in opened:
            await self.hub.attach(ws, self.a)
        self.assertEqual([ws.closed for ws in opened], [True] + [False] * 8)

    async def test_unlink_removes(self):
        await self.up(self.login_a, "unlink", {})
        await asyncio.sleep(0.5)
        self.assertIsNone(await self.row(self.a, self.ref_a))
        self.assertNotIn(self.login_a, self.broker.clients)


if __name__ == "__main__":
    unittest.main()
