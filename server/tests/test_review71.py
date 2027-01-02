# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Regression tests for the findings of the 71st review of the server. Where an order matters it is set at the lock
boundary or by a gate."""
import asyncio
import json
import os
import threading
import unittest
from unittest import mock

from tests import fakerun
from tests.apphelper import AppCase
from tests.autohelper import AutoCase, stamp
from tests import test_presence
from tests.test_review25 import Case, arrivals
from tests.test_review33 import Installed
from msbweb import broker as brokermod, data, locks
from msbsetup import backup, common, maintain, steps, upgrade


def real_broker():
    one = brokermod.Broker(mock.Mock())
    one.connected = asyncio.Event()
    one.connected.set()
    one._loop = asyncio.get_running_loop()
    return one


async def turns():
    for _ in range(6):
        await asyncio.sleep(0)


class NumberedAsReceived(unittest.IsolatedAsyncioTestCase):
    """Important 1: the number of a report is taken in the MQTT thread, not when the loop gets to it."""

    async def test_a_report_received_before_the_send_boundary_is_numbered_before_it(self):
        one, got = real_broker(), []
        one.on_message(lambda topic, payload, retain, number: got.append(number))
        thread = threading.Thread(target=one._on_message,
                                  args=(None, None, mock.Mock(topic="t", payload=b"1", retain=False)))
        thread.start()
        thread.join()
        boundary = one.stamp()                              # a command leaves; the report is still on its way
        await turns()
        self.assertEqual(len(got), 1)
        self.assertLess(got[0], boundary)


class ReportOnItsWay(Case):
    async def test_it_confirms_nothing_of_a_command_that_left_meanwhile(self):
        unit = await self.unit(target=25)
        unit.applies = False
        await self.rule(unit, at="07:00", actions={"target": 22})
        self.clock.now = stamp(4, 7)
        await unit.report()
        with arrivals("login") as waiting:
            async with locks.login(unit.login):
                waiting.get_nowait()                        # this test's own
                await self.engine.tick()
                await waiting.get()                         # the command waits for the login's lock
                received = self.broker.stamp()              # the report is in the MQTT thread now
        await self.engine.settle()
        self.broker.deliver(f"msb/d/{unit.login}/up/state",
                            json.dumps({**unit.state, "target": 22}).encode(), False, received)
        await self.services.store.drain()
        await self.step(1)
        self.assertEqual((unit.commands, await self.held(unit)), ([{"target": 22}], {"target": 22}))

    async def test_the_boundary_is_taken_as_the_command_has_left(self):
        unit = await self.unit()
        publish, during = self.broker.publish, []

        def receiving(topic, payload):
            during.append(self.broker.stamp())              # received while the command is handed over
            publish(topic, payload)

        self.broker.publish = receiving
        status, _ = await self.services.commands.send(self.user.id, unit.ref, {"target": 20})
        self.assertEqual(status, 200)
        self.assertGreater(self.services.commands.published[unit.ref], during[0])


class CredentialAnswerFirst(unittest.IsolatedAsyncioTestCase):
    """Important 3: the end of a credential is told before any message that follows the broker's answer."""

    def broker(self):
        one, order = real_broker(), []
        one._request_lock = asyncio.Lock()
        one._client = mock.Mock()
        one._client.publish.return_value = mock.Mock(rc=brokermod.mqtt.MQTT_ERR_SUCCESS)
        one.on_credentials(lambda login: order.append("credentials " + login))
        one.on_message(lambda *message: order.append("message"))
        return one, order

    async def test_the_answer_of_a_new_password(self):
        one, order = self.broker()
        task = asyncio.create_task(one.set_password("ab", "x"))
        await turns()
        correlation = one._waiting[0]
        answer = json.dumps({"responses": [{"correlationData": correlation}]}).encode()
        one._loop.call_soon(one._deliver, brokermod.RESPONSE, answer, False, 1)
        one._loop.call_soon(one._deliver, "msb/d/x/up/state", b"{}", False, 2)
        await task
        self.assertEqual(order, ["credentials ab", "message"])

    async def test_a_request_without_an_answer_counts_as_done(self):
        one, order = self.broker()
        with mock.patch.object(brokermod, "REQUEST_TIMEOUT", 0.01), self.assertRaises(brokermod.BrokerError):
            await one.set_password("ab", "x")
        self.assertEqual(order, ["credentials ab"])


class FormerLogin(AppCase):
    """Important 3: what was sent with a login that has been replaced does nothing to the new one."""

    linked = test_presence.Retired.linked

    async def relink(self, user, login, ref):
        async with locks.account(user.id):
            self.assertEqual(await self.services.devices.move_and_add(login, "new", user.id), ref)

    async def after(self, user, login, ref):
        store = self.services.store
        await store.drain()
        await asyncio.gather(*list(store._tasks), return_exceptions=True)
        row = await data.dongle_any_state(self.db, user.id, ref)
        self.assertIsNotNone(row, "the new link was removed")
        self.assertEqual((row.state, store.online(row), row.last_seen), ("linked", False, None))
        self.assertIn(login, self.broker.clients)

    async def queued(self, *messages_):
        user, login, ref = await self.linked()
        store, gate = self.services.store, [True]
        store.held_back = lambda: gate[0]
        for kind, payload in messages_:
            self.broker.deliver(f"msb/d/{login}/up/{kind}", payload)
        await asyncio.sleep(0.05)
        await self.relink(user, login, ref)
        gate[0] = False
        await self.after(user, login, ref)

    async def test_a_queued_unlink_of_the_former_login(self):
        await self.queued(("unlink", b"{}"))

    async def test_a_queued_hello_of_the_former_login(self):
        await self.queued(("hello", b'{"fw":"x","proto":1}'))

    async def test_an_unlink_that_waits_for_the_lock_is_checked_again(self):
        user, login, ref = await self.linked()
        store = self.services.store
        async with locks.login(login):
            self.broker.deliver(f"msb/d/{login}/up/unlink", b"{}")
            await store.drain()                             # the removal waits for the lock
            await asyncio.sleep(0.05)
            await self.broker.set_password(login, "new")
        await self.after(user, login, ref)

    async def test_an_unlink_of_the_present_login_still_removes(self):
        user, login, ref = await self.linked()
        self.broker.deliver(f"msb/d/{login}/up/unlink", b"{}")
        await self.services.store.drain()
        await asyncio.gather(*list(self.services.store._tasks))
        self.assertIsNone(await data.dongle_any_state(self.db, user.id, ref))


class StrayKeptUntilCleared(AppCase):
    """Minor 1: a client without a row stays findable until the flag of its name is cleared."""

    linked = test_presence.Retired.linked

    async def test_a_clear_that_fails_is_repeated(self):
        await self.linked()
        stray = "cd" * 16
        await self.broker.add_dongle(stray, "x")
        self.broker.failing_calls = {"clear"}
        with self.assertRaises(brokermod.BrokerError):
            await self.services.devices._reconcile()
        self.assertEqual(self.broker.clients[stray]["enabled"], False)
        self.broker.failing_calls = set()
        await self.services.devices._reconcile()
        self.assertEqual(self.broker.cleared, [stray])
        self.assertNotIn(stray, self.broker.clients)


class SweepGoesOn(AutoCase):
    """Minor 4: a question that fails is asked again, and the others are not left out."""

    ready, swept, replay, hellos = (test_presence.Replayed.ready, test_presence.Replayed.swept,
                                    test_presence.Replayed.replay, test_presence.Replayed.hellos)

    def failing_once(self, login):
        publish, failed = self.broker.publish, []

        def once(topic, payload):
            if topic == f"msb/d/{login}/down/hello" and not failed:
                failed.append(topic)
                raise brokermod.BrokerError("publish")
            publish(topic, payload)

        self.broker.publish = once
        return failed

    async def session(self):
        self.services.store.retry_wait = 0.01
        self.broker.published.clear()
        self.broker.go_down()
        self.broker.come_up()

    async def test_a_failed_publish_of_the_sweep(self):
        units = [await self.unit(online=False) for _ in range(3)]
        await self.ready()
        failed = [self.failing_once(unit.login) for unit in units[:1]]
        await self.session()
        await asyncio.wait_for(self.services.store._sweep, 5)
        self.assertTrue(failed[0])
        self.assertEqual([len(self.hellos(unit)) for unit in units], [1, 1, 1])

    async def test_a_passing_database_error(self):
        units = [await self.unit(online=False) for _ in range(2)]
        await self.ready()
        store = self.services.store
        real, failed = store._publish, []

        async def once(row, kind, document):
            if kind == "hello" and not failed:
                failed.append(row)
                raise ConnectionError("the database is away")
            return await real(row, kind, document)

        with mock.patch.object(store, "_publish", once):
            await self.session()
            await asyncio.wait_for(store._sweep, 5)
        self.assertTrue(failed)
        self.assertEqual([len(self.hellos(unit)) for unit in units], [1, 1])

    async def test_a_late_hint_uses_the_same_queue(self):
        await self.swept()
        unit = await self.unit(online=False)
        store = self.services.store
        store.retry_wait = 0.01
        self.broker.published.clear()
        failed = self.failing_once(unit.login)
        await self.replay(unit.login, "online", b"1")
        await asyncio.wait_for(store._sweep, 5)
        self.assertTrue(failed)
        self.assertEqual(len(self.hellos(unit)), 1)
        self.assertIn(unit.login, store._probed)


class OldProgramsShutOut(Installed):
    """Important 2: an installed program of the earlier version does not take the upgrade's lock, so what is started
    during an upgrade has to be this version's, and nothing of the former may still run."""

    def link(self, name="msb-signup"):
        return os.readlink(self.machine.path(common.SBIN + "/" + name))

    def test_what_is_started_during_the_upgrade_keeps_to_the_lock(self):
        ctx = self.new_run()
        installed = common.CURRENT + "/setup/msb-signup"
        self.assertEqual(self.link(), installed)
        seen = []

        def during():
            seen.append((self.link(), self.link("msb-totp"), self.link("msb-backup")))
            return backup.make(ctx.runner, ctx.root)

        self.apply(ctx, make_backup=during)
        new = common.OPT_DIR + "/1.1.0/setup/"
        self.assertEqual(seen, [(new + "msb-signup", new + "msb-totp", new + "msb-backup")])
        self.assertEqual(self.link(), installed)

    def test_the_links_come_back_after_a_failed_backup_and_a_rollback(self):
        def broken():
            raise common.Stop("disk full")

        ctx = self.new_run()
        with self.assertRaises(common.Stop):
            self.apply(ctx, make_backup=broken)
        self.assertEqual(self.link(), common.CURRENT + "/setup/msb-signup")
        with mock.patch.object(steps, "healthy", return_value=False), self.assertRaises(common.Stop):
            self.apply(ctx)
        self.assertEqual(self.link(), common.CURRENT + "/setup/msb-signup")
        self.assertTrue(os.path.islink(self.machine.path(common.SBIN + "/msb-totp")))

    def test_an_earlier_program_that_still_runs_stops_the_upgrade(self):
        ctx = self.new_run()
        self.machine.put("/proc/4242/cmdline", "/usr/bin/python3\0-I\0/usr/local/sbin/msb-totp\0off\0")
        self.machine.put("/proc/4243/cmdline", "sudo\0/usr/local/sbin/msb-backup\0")
        with self.assertRaises(common.Stop) as stop:
            self.apply(ctx)
        self.assertIn("msb-totp still runs", str(stop.exception))
        self.assertNotIn(("systemctl", "stop", "msb-web"), self.ran())
        self.assertEqual(self.link(), common.CURRENT + "/setup/msb-signup")

    def test_the_other_writers_are_refused_too(self):
        ctx = self.new_run()
        with common.exclusive(ctx.root):
            for what in (lambda: maintain.check_ranges(ctx), lambda: maintain.limit_ssh(ctx, fakerun.FROM, []),
                         lambda: maintain.uninstall(ctx)):
                with self.assertRaises(common.Stop) as stop:
                    what()
                self.assertIn("an upgrade or another change is running", str(stop.exception))


class EffectiveBroker(Installed):
    """Important 5: what mosquitto reads as a whole, and what it then does, before maintenance mode ends."""

    def edit(self, old, new):
        text = self.machine.get(common.MOSQUITTO_CONF)
        self.assertIn(old, text)
        self.machine.put(common.MOSQUITTO_CONF, text.replace(old, new))

    def refused(self, ctx):
        with self.assertRaises(common.Stop):
            self.apply(ctx)
        return "\n".join(ctx.io.said)

    def included(self, line):
        ctx = self.new_run()
        self.edit("retain_available true", "retain_available true\ninclude_dir /etc/mosquitto/extra")
        self.machine.put("/etc/mosquitto/extra/own.conf", "# own\n" + line + "\n")
        return self.refused(ctx)

    def test_an_included_file_that_switches_retain_off(self):
        self.assertIn("own.conf holds 'retain_available false'", self.included("retain_available false"))

    def test_an_included_file_that_switches_persistence_on(self):
        self.assertIn("own.conf holds 'persistence true'", self.included("persistence true"))

    def test_persistence_switched_on_in_the_main_file(self):
        ctx = self.new_run()
        self.edit("persistence false", "persistence 1")
        self.assertIn("holds 'persistence 1'", self.refused(ctx))

    def test_the_running_broker_is_tried_with_the_web_app_stopped(self):
        ctx = self.new_run()
        seen = []

        def check(*args):
            web = [argv[1] for argv in self.ran() if argv[0] == "systemctl" and argv[-1] == "msb-web"]
            seen.append((web[-1], os.path.exists(self.machine.path(common.MAINTENANCE))))
            return []

        with mock.patch.object(ctx.broker_setup, "check_refusals", check):
            self.apply(ctx)
        self.assertEqual(seen, [("stop", True)])

    def test_a_broker_that_fails_the_try_is_rolled_back(self):
        ctx = self.new_run()
        ctx.broker_setup.refusals = ["a retained online flag is not replayed"]
        self.assertIn("a retained online flag is not replayed", self.refused(ctx))
        self.assertEqual(os.readlink(self.machine.path(common.CURRENT)), common.OPT_DIR + "/1.0.0")


if __name__ == "__main__":
    unittest.main()
