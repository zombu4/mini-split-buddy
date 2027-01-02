# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The retained online flag: what the broker replays, what clears it, and what one broker connection says about the
next (firmware 2.6.0-rc2; the flag of earlier firmware, not retained, works as before)."""
import asyncio
import json
import unittest
from unittest import mock

from tests.apphelper import AppCase
from tests.autohelper import AutoCase
from msbweb import broker as brokermod, data, locks
from msbsetup import mosquitto


class BrokerConfiguration(unittest.TestCase):
    def test_retained_messages_live_in_memory_only(self):
        lines = mosquitto.render_conf(mosquitto.Paths(plugin="/p.so")).splitlines()
        self.assertIn("retain_available true", lines)
        self.assertIn("persistence false", lines)
        self.assertNotIn("retain_available false", lines)


class Connection(unittest.IsolatedAsyncioTestCase):
    def broker(self):
        one = brokermod.Broker(mock.Mock())
        one.connected = asyncio.Event()
        one._loop = asyncio.get_running_loop()
        return one

    async def turns(self):
        for _ in range(4):
            await asyncio.sleep(0)

    async def test_the_retain_flag_reaches_the_intake(self):
        one, got = self.broker(), []
        one.on_message(lambda *message: got.append(message))
        for retain in (True, False):
            one._on_message(None, None, mock.Mock(topic="t", payload=b"1", retain=retain))
        await self.turns()
        self.assertEqual([message[:3] for message in got], [("t", b"1", True), ("t", b"1", False)])
        self.assertLess(got[0][3], got[1][3])               # numbered in the order received

    async def test_a_loss_before_the_subscriptions_were_acknowledged_is_told(self):
        one, lost = self.broker(), []
        one.on_disconnected(lambda: lost.append(True))
        one._on_disconnect(None, None, None, None)
        await self.turns()
        self.assertEqual(lost, [True])

    async def test_a_retry_of_an_earlier_connection_does_nothing(self):
        one, client = self.broker(), mock.Mock()
        client.subscribe.return_value = (0, 7)
        ok, no = mock.Mock(is_failure=False), mock.Mock(is_failure=True)
        with mock.patch.object(brokermod, "SUBSCRIBE_AGAIN", 0.05):
            one._on_connect(client, None, None, ok)
            one._on_subscribe(client, None, 7, [ok, no])
            await self.turns()
            one._on_disconnect(client, None, None, None)
            await asyncio.sleep(0.1)
        self.assertEqual(client.subscribe.call_count, 1)

    async def test_a_session_is_ready_once(self):
        one, client, ready = self.broker(), mock.Mock(), []
        client.subscribe.return_value = (0, 7)
        one.on_connected(lambda: ready.append(True))
        ok = mock.Mock(is_failure=False)
        for _ in range(2):
            one._on_connect(client, None, None, ok)
            one._on_subscribe(client, None, 7, [ok, ok])
            await self.turns()
        self.assertEqual(ready, [True])

    def publisher(self):
        one = self.broker()
        one.connected.set()
        one._client = mock.Mock()
        one._client.publish.return_value = mock.Mock(rc=brokermod.mqtt.MQTT_ERR_SUCCESS, mid=9)
        return one

    async def test_a_clear_is_an_empty_retained_publish_that_waits_for_the_acknowledgment(self):
        one, login = self.publisher(), "ab" * 16
        task = asyncio.create_task(one.clear_online(login))
        await self.turns()
        self.assertFalse(task.done())
        one._client.publish.assert_called_once_with(f"msb/d/{login}/up/online", b"", qos=1, retain=True)
        one._on_publish(None, None, 9)
        await asyncio.wait_for(task, 1)

    async def test_a_clear_fails_where_the_broker_is_lost_or_does_not_answer(self):
        one = self.publisher()
        task = asyncio.create_task(one.clear_online("ab" * 16))
        await self.turns()
        one._on_disconnect(None, None, None, None)
        with self.assertRaises(brokermod.BrokerError):
            await task
        one = self.publisher()
        with mock.patch.object(brokermod, "REQUEST_TIMEOUT", 0.05), self.assertRaises(brokermod.BrokerError):
            await one.clear_online("ab" * 16)
        one = self.publisher()
        one._client.publish.return_value = mock.Mock(rc=brokermod.mqtt.MQTT_ERR_NO_CONN)
        with self.assertRaises(brokermod.BrokerError):
            await one.clear_online("ab" * 16)


class Replayed(AutoCase):
    async def ready(self):
        while not self.services.ready:
            await asyncio.sleep(0.01)

    async def swept(self):
        """A broker session whose sweep is over."""
        await self.ready()
        self.broker.go_down()
        self.broker.come_up()
        await self.services.store._sweep
        await self.services.settle()

    async def replay(self, login, kind, payload):
        self.broker.deliver(f"msb/d/{login}/up/{kind}", payload, retain=True)
        await self.services.store.drain()
        await asyncio.gather(*list(self.services.store._tasks))

    def hellos(self, unit):
        return [t for t, _ in self.broker.published if t == f"msb/d/{unit.login}/down/hello"]

    async def shown(self, unit):
        row = await data.dongle(self.db, self.user.id, unit.ref)
        return self.services.store.online(row), row.last_seen

    async def test_a_replayed_one_asks_once_and_opens_nothing(self):
        await self.swept()
        unit = await self.unit(online=False)
        self.broker.published.clear()
        for _ in range(3):
            await self.replay(unit.login, "online", b"1")
        self.assertEqual(len(self.hellos(unit)), 1)
        self.assertEqual(await self.shown(unit), (False, None))
        status, _ = await self.services.commands.send(self.user.id, unit.ref, {"target": 20})
        self.assertEqual((status, unit.commands), (409, []))
        await unit.report()                                 # the answer, live
        self.assertTrue((await self.shown(unit))[0])

    async def test_a_replayed_zero_does_not_undo_a_live_one(self):
        unit = await self.unit()
        await self.replay(unit.login, "online", b"0")
        self.assertTrue((await self.shown(unit))[0])

    async def test_the_sweep_of_the_session_is_the_one_question(self):
        unit = await self.unit(online=False)
        await self.ready()
        self.services.store.hello_interval = 3600
        self.broker.published.clear()
        self.broker.go_down()
        self.broker.come_up()
        await asyncio.sleep(0.2)                            # the sweep has asked and now waits
        self.broker.deliver(f"msb/d/{unit.login}/up/online", b"1", retain=True)
        await asyncio.sleep(0.1)
        self.assertEqual(len(self.hellos(unit)), 1)

    async def test_every_other_replayed_topic_is_dropped(self):
        unit = await self.unit(online=False)
        for kind, payload in (("state", json.dumps(unit.state).encode()), ("caps", b'{"protocol":"AUX"}'),
                              ("hello", b'{"fw":"x","proto":1}'), ("unlink", b"{}")):
            await self.replay(unit.login, kind, payload)
        row = await data.dongle(self.db, self.user.id, unit.ref)
        self.assertEqual(row.state, "linked")
        self.assertEqual((self.services.store.state(row), self.services.store.caps(row)), (None, None))
        self.assertEqual(await self.shown(unit), (False, None))

    async def test_an_empty_or_unknown_flag_says_nothing(self):
        unit = await self.unit()
        away = await self.unit(online=False)
        for payload in (b"", b"x", b"10"):
            unit.send("online", payload)
            away.send("online", payload)
        await self.services.store.drain()
        self.assertTrue((await self.shown(unit))[0])
        self.assertEqual(await self.shown(away), (False, None))

    async def test_a_report_before_the_session_was_ready_does_not_outlive_it(self):
        unit = await self.unit(online=False)
        self.broker.connected.clear()                       # connected, subscriptions not acknowledged yet
        with mock.patch.object(self.broker, "publish"):     # what greets the dongle is not under test
            unit.send("online", b"1")
            await self.services.store.drain()
        self.assertTrue((await self.shown(unit))[0])
        self.broker.go_down()
        self.assertFalse((await self.shown(unit))[0])


class Retired(AppCase):
    async def linked(self):
        user = await self.sign_in("alice")
        login, ref = await self.dongle(user)
        self.broker.calls.clear()
        return user, login, ref

    def names(self):
        return [name for name, _ in self.broker.calls if name in ("disable", "delete", "clear", "add", "password")]

    async def test_a_removal_clears_the_flag_after_the_client_is_gone(self):
        user, login, ref = await self.linked()
        self.assertTrue(await self.services.devices.remove(user.id, ref))
        self.assertEqual((self.names(), self.broker.cleared), (["disable", "clear", "delete"], [login]))

    async def test_a_clear_that_failed_is_repeated_before_the_row_goes(self):
        user, login, ref = await self.linked()
        self.broker.failing_calls = {"clear"}
        with self.assertRaises(brokermod.BrokerError):
            await self.services.devices.remove(user.id, ref)
        self.assertEqual((await data.dongle_any_state(self.db, user.id, ref)).state, "removing")
        self.broker.failing_calls = set()
        await self.services.devices.reconcile()
        self.assertEqual(self.broker.cleared, [login])
        self.assertIsNone(await data.dongle_any_state(self.db, user.id, ref))

    async def test_a_new_password_for_the_same_dongle_clears_nothing(self):
        user, login, ref = await self.linked()
        async with locks.account(user.id):
            self.assertEqual(await self.services.devices.move_and_add(login, "s2", user.id), ref)
        del self.broker.clients[login]                      # and a client that has to be made anew
        async with locks.account(user.id):
            self.assertEqual(await self.services.devices.move_and_add(login, "s3", user.id), ref)
        self.assertEqual(self.broker.cleared, [])

    async def test_an_unfinished_row_of_another_account_is_cleared_before_the_new_login(self):
        user, login, ref = await self.linked()
        await data.set_dongle_state(self.db, user.id, ref, "removing")
        other = await self.fx.account("bob")
        async with locks.account(other):
            await self.services.devices.move_and_add(login, "s2", other)
        self.assertEqual(self.names()[:3], ["disable", "clear", "delete"])
        self.assertEqual(self.broker.cleared, [login])

    async def test_a_client_without_a_row_is_cleared(self):
        await self.linked()
        stray = "cd" * 16
        await self.broker.add_dongle(stray, "x")
        await self.services.devices.reconcile()
        self.assertEqual(self.broker.cleared, [stray])


if __name__ == "__main__":
    unittest.main()
