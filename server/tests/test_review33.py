# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""One test for each finding of the whole-server review, and for the put-back after an AUX clean without a wait."""
import asyncio
import json
import math
import os
import time
import shutil
import unittest
from unittest import mock

from aiohttp import WSMsgType

from tests import fakerun
from tests.apphelper import ORIGIN, PASSWORD, AppCase
from tests.autohelper import AutoCase, caps, stamp
from msbweb import broker as brokermod, data, db as dbmod, limits, notices, security, sockets
from msbsetup import backup, common, maintain, steps, upgrade

CHANGED = "another correct horse battery"


class CredentialIssue(AppCase):
    """A password change between the check of the old password and the insert of the credential."""

    async def race(self, sign_in, change):
        real = security.verify_password_async
        verified, go = asyncio.Event(), asyncio.Event()
        first = []

        async def held(stored, password):
            good = await real(stored, password)
            if not first:
                first.append(True)
                verified.set()
                await go.wait()
            return good

        user = await self.sign_in("alice")
        self.services.known_address.forget(user.id)
        with mock.patch.object(security, "verify_password_async", held):
            task = asyncio.create_task(sign_in())
            await verified.wait()
            await change(user)
            go.set()
            return user, await task

    async def change_password(self, user):
        with mock.patch.object(security, "verify_password_async", mock.AsyncMock(return_value=True)):
            response = await user.call("PATCH", "/api/v1/account", {"password": PASSWORD, "new_password": CHANGED})
        self.assertEqual(response.status, 200, await response.text())

    async def reset_password(self, user):
        stored = security.token_hash("t" * 64)
        await self.db.execute("INSERT INTO mail_tokens (token_hash, account_id, purpose, expiry) "
                              "VALUES (%s, %s, 'reset', %s)", (stored, user.id, int(time.time()) + 600))
        self.assertEqual(await self.services.accounts.apply_reset(self.db, "t" * 64, CHANGED), user.id)

    async def sign(self, **more):
        response = await self.client.post("/api/v1/session", json={"user": "alice", "password": PASSWORD, **more},
                                          headers={"Origin": ORIGIN})
        self.client.session.cookie_jar.clear()
        return response

    async def count(self, table, user):
        return len(await self.db.fetch(f"SELECT 1 FROM {table} WHERE account_id = %s", (user.id,)))

    async def test_no_session_for_a_password_that_was_changed_meanwhile(self):
        for change in (self.change_password, self.reset_password):
            with self.subTest(change=change.__name__):
                await self.db.execute("DELETE FROM accounts")
                user, response = await self.race(self.sign, change)
                self.assertEqual(response.status, 401, await response.text())
                # Only the browser that made the change has a new one; a reset leaves none.
                self.assertEqual(await self.count("sessions", user), 1 if change == self.change_password else 0)

    async def test_no_app_token_for_a_password_that_was_changed_meanwhile(self):
        for change in (self.change_password, self.reset_password):
            with self.subTest(change=change.__name__):
                await self.db.execute("DELETE FROM accounts")
                user, response = await self.race(lambda: self.sign(app="phone"), change)
                self.assertEqual(response.status, 401, await response.text())
                self.assertEqual(await self.count("app_tokens", user), 0)


class Reconcile(AppCase):
    """The state of a login is taken from the database when it is applied."""

    async def linked(self):
        user = await self.sign_in("alice")
        login, _ = await self.dongle(user)
        await self.services.devices.reconcile()
        return user, login

    def between(self, step):
        """step() runs after reconcile has read what it decides by, before it applies anything."""
        real = self.services.devices.all_linked

        async def all_linked():
            rows = await real()
            await step()
            return rows

        return mock.patch.object(self.services.devices, "all_linked", all_linked)

    async def test_a_disable_during_the_pass_stays(self):
        user, login = await self.linked()
        with self.between(lambda: self.services.devices.disable_account(user.id)):
            await self.services.devices.reconcile()
        self.assertFalse(self.broker.clients[login]["enabled"])

    async def test_an_enable_during_the_pass_stays(self):
        user, login = await self.linked()
        await self.services.devices.disable_account(user.id)
        with self.between(lambda: self.services.devices.enable_account(user.id)):
            await self.services.devices.reconcile()
        self.assertTrue(self.broker.clients[login]["enabled"])

    async def test_a_disable_does_not_undo_an_enable_that_overtook_it(self):
        user, login = await self.linked()
        listener = self.services.devices.account_listeners

        async def enable(account_id):
            await self.services.devices.enable_account(account_id)

        listener.append(enable)
        await self.services.devices.disable_account(user.id)
        self.assertTrue(self.broker.clients[login]["enabled"])

    async def test_one_pass_at_a_time(self):
        while not self.services.ready:       # the start-up work runs its own pass
            await asyncio.sleep(0.01)
        running, most, passes = [0], [0], [0]
        real = self.services.devices.reconcile

        async def counted():
            running[0] += 1
            passes[0] += 1
            most[0] = max(most[0], running[0])
            await real()
            running[0] -= 1

        with mock.patch.object(self.services.devices, "reconcile", counted):
            for _ in range(5):
                self.services.devices.reconcile_soon(self.services.spawn)
                await asyncio.sleep(0)
            await self.services.settle()
        self.assertEqual((most[0], passes[0]), (1, 2))


class TimedBlock(AppCase):
    async def test_a_block_that_ran_out_during_a_database_outage_is_ended_later(self):
        user = await self.sign_in("alice")
        login, ref = await self.dongle(user)
        self.broker.clients[login]["enabled"] = False
        real, failures = self.db.fetchone, [2]

        async def down(sql, args=()):
            if failures[0]:
                failures[0] -= 1
                raise dbmod.Unavailable[0]("down")
            return await real(sql, args)

        self.services.devices.block_retry = 0
        with mock.patch.object(self.db, "fetchone", down):
            self.services.devices._set_timer(login, user.id, ref, 0)
            await self.services.devices._timers[login]
        self.assertTrue(self.broker.clients[login]["enabled"])


class Watching(AppCase):
    async def open(self, user):
        return await self.client.ws_connect("/api/v1/ws", headers={**user.headers(), "Origin": ORIGIN})

    async def test_a_second_watch_of_the_same_dongle_costs_nothing(self):
        user = await self.sign_in("alice")
        login, ref = await self.dongle(user)
        socket = await self.open(user)
        await socket.send_json({"type": "watch", "dongle": ref})
        self.assertEqual((await socket.receive_json(timeout=5))["type"], "online")
        # "online" is queued before the watch leaves: the next frame's answer says the first one is done with.
        await socket.send_json({"type": "watch", "dongle": "x"})
        self.assertEqual((await socket.receive_json(timeout=5))["type"], "removed")
        sent = len(self.broker.published)
        await socket.send_json({"type": "watch", "dongle": ref})
        await socket.send_json({"type": "watch", "dongle": "x"})
        self.assertEqual(await socket.receive_json(timeout=5), {"type": "removed", "dongle": None, "data": None})
        self.assertEqual(len(self.broker.published), sent)
        await socket.close()

    async def test_watch_frames_are_limited_for_each_credential(self):
        user = await self.sign_in("alice")
        socket = await self.open(user)
        _, count, _ = limits.LIMITS["watch_per_credential"]
        with mock.patch.object(data, "dongle", mock.AsyncMock(return_value=None)) as looked:
            for _ in range(count + 5):
                await socket.send_json({"type": "watch", "dongle": "0123456789abcdef"})
            while (await socket.receive(timeout=5)).type == WSMsgType.TEXT:
                pass
        self.assertEqual((looked.await_count, socket.close_code), (count, 1013))


class Reader:
    """A socket: stuck ones never take anything."""

    def __init__(self, stuck=False):
        self.stuck, self.sent, self.closed = stuck, [], False

    async def send_json(self, value):
        if self.stuck:
            await asyncio.Event().wait()
        self.sent.append(value)

    async def close(self):
        self.closed = True


class Row:
    def __init__(self, ref):
        self.ref = ref


class SlowReaders(unittest.IsolatedAsyncioTestCase):
    def setUp(self):
        self.hub = sockets.Hub(None, None)
        patcher = mock.patch.object(data, "dongle", mock.AsyncMock(return_value=True))
        patcher.start()
        self.addCleanup(patcher.stop)

    async def attach(self, reader, account=1, ref="a", **more):
        await self.hub.attach(reader, account, **more)
        self.hub._sockets[reader].refs.add(ref)

    async def test_a_push_does_not_wait_for_a_reader(self):
        stuck, well = Reader(stuck=True), Reader()
        await self.attach(stuck)
        await self.attach(well, 2, "b")
        async with asyncio.timeout(1):          # far under the time a send may take
            for number in range(3):
                await self.hub.push(Row("a"), "state", number)
            await self.hub.push(Row("b"), "state", 9)
        await asyncio.wait([self.hub._sockets[well].writer], timeout=1)
        self.assertEqual(well.sent, [{"type": "state", "dongle": "b", "data": 9}])
        # Only the newest of what shows how a dongle is waits.
        self.assertLessEqual(len(self.hub._sockets[stuck].queue), 1)
        self.hub.detach(stuck)

    async def test_a_full_queue_closes_the_reader(self):
        stuck, cut = Reader(stuck=True), []
        await self.attach(stuck, abort=lambda: cut.append(True))
        async with asyncio.timeout(1):
            for number in range(sockets.QUEUE_MAX + 2):
                await self.hub.push_account(1, "notice", {"id": number})
        self.assertEqual((cut, self.hub._sockets), ([True], {}))

    async def test_a_reader_that_times_out_is_closed(self):
        stuck = Reader(stuck=True)
        await self.attach(stuck)
        with mock.patch.object(sockets, "SEND_TIMEOUT", 0.01):
            await self.hub.push(Row("a"), "state", 1)
            await self.hub.settle()
        self.assertEqual((stuck.closed, self.hub._sockets), (True, {}))

    async def test_sockets_attached_together_stay_within_the_limit(self):
        class SlowClose(Reader):
            async def close(self):
                await asyncio.sleep(0)
                await asyncio.sleep(0)
                self.closed = True

        limit = limits.number("sockets_per_account")
        for _ in range(limit):
            await self.hub.attach(SlowClose(), 1)
        counts = []
        real = self.hub._shut

        async def counted(socket):
            counts.append(len(self.hub._sockets))
            await real(socket)

        self.hub._shut = counted
        await asyncio.gather(*(self.hub.attach(SlowClose(), 1) for _ in range(3)))
        self.assertEqual(len(self.hub._sockets), limit)
        self.assertLessEqual(max(counts), limit)


class Publishing(unittest.IsolatedAsyncioTestCase):
    async def test_a_publish_that_was_not_handed_over_raises(self):
        one = brokermod.Broker(mock.Mock())
        one.connected = asyncio.Event()
        one.connected.set()
        one._client = mock.Mock()
        one._client.publish.return_value = mock.Mock(rc=brokermod.mqtt.MQTT_ERR_NO_CONN)
        with self.assertRaises(brokermod.BrokerError):
            one.publish("msb/d/x/down/cmd", b"{}")

    async def test_connected_only_once_both_subscriptions_are_acknowledged(self):
        one = brokermod.Broker(mock.Mock())
        one.connected = asyncio.Event()
        one._loop = asyncio.get_running_loop()
        client = mock.Mock()
        client.subscribe.return_value = (0, 7)
        ok, no = mock.Mock(is_failure=False), mock.Mock(is_failure=True)
        one._on_connect(client, None, None, ok)
        await asyncio.sleep(0)
        self.assertFalse(one.connected.is_set())
        with mock.patch.object(brokermod, "SUBSCRIBE_AGAIN", 0):
            one._on_subscribe(client, None, 7, [ok, no])
            for _ in range(3):
                await asyncio.sleep(0)
        self.assertFalse(one.connected.is_set())
        self.assertEqual(client.subscribe.call_count, 2)
        one._on_subscribe(client, None, 7, [ok, ok])
        await asyncio.sleep(0)
        self.assertTrue(one.connected.is_set())


class LostBroker(AutoCase):
    async def test_nobody_counts_as_online_after_the_broker_was_lost(self):
        unit = await self.unit()
        row = await data.dongle(self.db, self.user.id, unit.ref)
        self.assertTrue(self.services.store.online(row))
        self.broker.go_down()
        self.assertFalse(self.services.store.online(row))
        self.assertFalse(self.engine.reachable(row))
        self.broker.come_up()
        status, _ = await self.services.commands.send(self.user.id, unit.ref, {"target": 20})
        self.assertEqual((status, unit.commands), (409, []))
        await unit.report()
        self.assertTrue(self.services.store.online(row))

    async def test_what_arrived_before_the_loss_is_no_evidence(self):
        unit = await self.unit(online=False)
        unit.send("state", unit.state)          # waits in the queue
        self.broker.go_down()
        await self.services.store.drain()
        self.assertFalse(self.services.store.online(await data.dongle(self.db, self.user.id, unit.ref)))

    async def test_one_hello_sweep_for_a_session(self):
        await self.unit()
        await self.unit()
        store = self.services.store
        store.hello_interval = 3600
        self.broker.go_down()
        self.broker.come_up()
        first = store._sweep
        self.broker.go_down()
        await asyncio.wait([first])
        self.assertTrue(first.cancelled())
        self.broker.come_up()
        self.assertIsNot(store._sweep, first)


class Unsendable(AutoCase):
    async def test_nothing_is_recorded_of_a_command_that_cannot_be_sent(self):
        unit = await self.unit()
        await self.rule(unit, at="07:00", actions={"target": 20})
        await unit.offline()
        await self.at(4, 7)
        with mock.patch.object(data, "set_dongle_settings", wraps=data.set_dongle_settings) as written:
            status, _ = await self.engine.command(self.user.id, unit.ref, {"target": math.inf})
        self.assertEqual(status, 400)
        self.assertEqual([c for c in written.await_args_list if c.kwargs.get("manual")], [])
        await self.step()
        self.assertEqual(await self.held(unit), {"target": 20})


class Health(AppCase):
    async def test_a_failed_start_up_is_not_healthy(self):
        while not self.services.ready:
            await asyncio.sleep(0.01)
        document = await (await self.client.get("/api/v1/health")).json()
        self.assertEqual(set(document), {"ok", "ready", "last_pass", "queued", "dropped"})
        self.services.startup_failure = "BrokerError"
        self.assertEqual((await self.client.get("/api/v1/health")).status, 503)
        response = await self.client.get("/api/v1/health", headers={"X-MSB-Client": "192.0.2.1"})
        self.assertEqual(await response.json(), {"ok": True})

    async def test_nobody_from_outside_is_served_during_an_upgrade_check(self):
        self.settings.maintenance = os.path.join(self.folder.name, "maintenance")
        user = await self.sign_in("alice")
        open(self.settings.maintenance, "w").close()
        outside = {"X-MSB-Client": "192.0.2.1"}
        response = await user.call("PATCH", "/api/v1/preferences", {"unit": "C"}, headers=outside)
        self.assertEqual(response.status, 503)
        self.assertEqual((await self.client.get("/api/v1/health")).status, 200)      # the installer's question
        os.remove(self.settings.maintenance)
        response = await user.call("PATCH", "/api/v1/preferences", {"unit": "C"}, headers=outside)
        self.assertEqual(response.status, 200)


class NoticeFile(unittest.TestCase):
    def test_the_file_is_held_from_the_read_to_the_write(self):
        import fcntl
        import tempfile
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, "notices.json")
            real, seen = notices._write, []

            def write(where, items):
                descriptor = os.open(folder, os.O_RDONLY)
                try:
                    fcntl.flock(descriptor, fcntl.LOCK_EX | fcntl.LOCK_NB)
                    seen.append("free")
                except BlockingIOError:
                    seen.append("held")
                finally:
                    os.close(descriptor)
                real(where, items)

            with mock.patch.object(notices, "_write", write):
                notices.raise_(path, "one", "text")
                notices.raise_(path, "two", "text")
                notices.clear(path, "one")
            self.assertEqual(seen, ["held"] * 3)
            self.assertEqual([n["id"] for n in notices.read(path)], ["two"])


# ---------------------------------------------------------------- upgrade, schema, keys

class Installed(unittest.TestCase):
    def setUp(self):
        self.installed = fakerun.Installed(self)
        self.machine = self.installed.machine

    def new_run(self):
        folder = fakerun.package(self.installed.folder, "1.1.0")
        target = self.machine.path(common.OPT_DIR + "/1.1.0")
        shutil.copytree(folder, target)
        self.installed.package = target
        return self.installed.run()

    def apply(self, ctx, make_backup=None):
        upgrade.apply(ctx, "1.1.0", "1.0.0", lambda name: False, lambda text: False,
                      make_backup=make_backup or (lambda: backup.make(ctx.runner, ctx.root)),
                      restore_database=lambda archive: backup.load_dump(ctx, archive))

    def ran(self):
        return [argv for argv, _, _ in self.machine.calls]


class UpgradeOrder(Installed):
    def test_the_backup_is_taken_with_the_web_app_stopped_after_the_packages(self):
        self.machine.packages -= {"tzdata"}
        self.apply(self.new_run())
        ran = self.ran()
        install = next(n for n, argv in enumerate(ran) if argv[:2] == ("apt-get", "install"))
        stop = ran.index(("systemctl", "stop", "msb-web"))
        dump = next(n for n, argv in enumerate(ran) if argv[0] == "mariadb-dump")
        self.assertTrue(install < stop < dump, (install, stop, dump))

    def test_a_failure_before_the_database_is_touched_puts_no_database_back(self):
        self.machine.packages -= {"tzdata"}
        ctx = self.new_run()
        real = self.machine.run

        def run(argv, input=None, env=None):
            if argv[:2] == ["apt-get", "install"]:
                return common.Result(100, "", "no space")
            return real(argv, input=input, env=env)

        self.machine.run = run
        self.machine.sql.clear()
        with self.assertRaises(common.Stop):
            self.apply(ctx)
        self.assertEqual([sql for sql in self.machine.sql if "DROP DATABASE" in sql], [])
        self.assertNotIn(("systemctl", "stop", "msb-web"), self.ran())

    def test_a_failed_backup_leaves_the_old_version_serving(self):
        def broken():
            raise common.Stop("disk full")

        ctx = self.new_run()
        self.machine.sql.clear()
        with self.assertRaises(common.Stop):
            self.apply(ctx, make_backup=broken)
        self.assertEqual(self.ran()[-1], ("systemctl", "start", "msb-web"))
        self.assertEqual([sql for sql in self.machine.sql if "DROP DATABASE" in sql], [])

    def test_nobody_is_served_until_the_new_version_is_checked(self):
        flag, seen = self.machine.path(common.MAINTENANCE), []
        real = steps.healthy

        def healthy(ctx, *args):
            seen.append(os.path.exists(flag))
            return real(ctx, *args)

        with mock.patch.object(steps, "healthy", healthy):
            self.apply(self.new_run())
        self.assertEqual((seen, os.path.exists(flag)), ([True], False))

    def test_a_rolled_back_upgrade_takes_the_mark_away(self):
        with mock.patch.object(steps, "healthy", lambda ctx, *args: False):
            with self.assertRaises(common.Stop):
                self.apply(self.new_run())
        self.assertFalse(os.path.exists(self.machine.path(common.MAINTENANCE)))


class SchemaRecovery(unittest.TestCase):
    """apply_schema against a database that has tables and no history."""

    def run_schema(self, manifest, rows):
        asked = []

        def mariadb(ctx, sql, database=None):
            asked.append(sql)
            if sql.startswith("SHOW TABLES LIKE"):
                return ""
            if sql.startswith("SHOW TABLES"):
                return "accounts\ndevices\n"
            if sql.startswith("SELECT EXISTS"):
                return "%d\n" % rows
            return ""

        ctx = mock.Mock(package=str(fakerun.FIXTURES.parent.parent), restore=None)
        ctx.manifest.has = lambda kind, name: (kind, name) in manifest
        with mock.patch.object(steps, "mariadb", mariadb):
            steps.apply_schema(ctx)
        return asked

    def refused(self, manifest, rows):
        with mock.patch.object(steps, "schema_files", return_value=[]):
            try:
                asked = self.run_schema(manifest, rows)
            except common.Stop:
                return True
        return not any("DROP DATABASE" in sql for sql in asked)

    def test_a_database_with_data_is_never_made_anew(self):
        self.assertTrue(self.refused({("database", "msb")}, 1))

    def test_a_finished_installation_is_never_made_anew(self):
        self.assertTrue(self.refused({("database", "msb"), ("state", "finished")}, 0))

    def test_a_database_the_installer_did_not_make_stays(self):
        self.assertTrue(self.refused(set(), 0))

    def test_an_unfinished_first_installation_without_data_starts_again(self):
        with mock.patch.object(steps, "schema_files", return_value=[]):
            asked = self.run_schema({("database", "msb")}, 0)
        self.assertTrue(any("DROP DATABASE" in sql for sql in asked))

    def test_a_history_with_a_step_missing_stops(self):
        with mock.patch.object(steps, "mariadb", lambda ctx, sql, database=None:
                               "schema_version\n" if sql.startswith("SHOW") else "7\t6\n"):
            with self.assertRaises(common.Stop):
                steps.schema_version(mock.Mock())


class ServerKey(Installed):
    def key(self, name="other.pem"):
        path = os.path.join(self.installed.folder, name)
        common.Runner().check(["openssl", "genpkey", "-algorithm", "EC", "-pkeyopt", "ec_paramgen_curve:P-256",
                               "-out", path])
        return path

    def held(self):
        return (self.machine.get(common.DONGLE_KEY), self.machine.get(common.DONGLE_CRT))

    def spare(self):
        """A key file whose public line is the server's spare."""
        path = self.key("spare-private.pem")
        public = common.Runner().check(["openssl", "pkey", "-in", path, "-pubout"]).out
        maintain.set_spare(self.installed.run(), "".join(public.split("\n")[1:-2]))
        return path

    def test_a_key_that_is_not_the_spare_is_refused(self):
        self.spare()
        before = self.held()
        with self.assertRaisesRegex(common.Stop, "not the spare"):
            maintain.install_key(self.installed.run(), self.key())
        self.assertEqual(self.held(), before)

    def test_replacing_with_an_unprovisioned_key_asks_first(self):
        before = self.held()
        ctx = self.installed.run({"Replace the server's key": "n"})
        with self.assertRaises(common.Stop):
            maintain.install_key(ctx, self.key(), unprovisioned=True)
        self.assertEqual(self.held(), before)
        ctx = self.installed.run({"Replace the server's key": "y"})
        maintain.install_key(ctx, self.key(), unprovisioned=True)
        self.assertNotEqual(self.held(), before)
        self.assertIn("linked again", ctx.io.text())

    def test_the_old_key_comes_back_where_the_new_one_does_not_serve(self):
        path = self.spare()
        before, line = self.held(), steps.read_env(self.machine.root)["CONNECTION_LINE"]
        with mock.patch.object(steps, "healthy", lambda ctx, *args: False):
            with self.assertRaises(common.Stop):
                maintain.install_key(self.installed.run(), path)
        self.assertEqual((self.held(), steps.read_env(self.machine.root)["CONNECTION_LINE"]), (before, line))
        self.assertEqual(self.ran()[-3:], [("systemctl", "restart", "mosquitto"), ("systemctl", "reload", "nginx"),
                                           ("systemctl", "restart", "msb-web")])


# ---------------------------------------------------------------- the put-back after an AUX clean

class PutBackAtOnce(AutoCase):
    async def run_clean(self, document, running, **extras):
        unit = await self.unit(document, online=False, mode="heat", target=24.0, fan="high", swing="vertical")
        await unit.online()
        number = await self.rule(unit, at="07:00", actions={"self_clean": True})
        await self.at(4, 7)
        for seconds in (1, 21, 1):
            await self.step(seconds)
        await unit.report()
        await self.step(21)
        await self.step(1)
        row = (await data.pending(self.db, self.user.id, unit.ref))[0]
        self.assertEqual(row["step"], "running")
        await self.step(3600)
        await unit.report()
        sent = len(unit.commands)
        await unit.report(mode="off", target=26.0, fan="auto", swing="off", extras={running: False})
        await self.step()                   # the pass that sees the end
        return unit, number, unit.commands[sent:]

    async def test_aux_is_put_back_in_the_pass_that_sees_the_end(self):
        unit, number, sent = await self.run_clean(caps(), "clean")
        self.assertEqual(sent, [{"power": True, "mode": "heat", "target": 24.0, "fan": "high", "swing": "vertical"}])
        self.assertEqual((await self.held(unit, number))["last_result"], "self clean done")

    async def test_aux_that_was_off_has_nothing_to_send(self):
        unit = await self.unit(caps(), mode="off")
        await self.rule(unit, at="07:00", actions={"self_clean": True})
        await self.at(4, 7)
        for seconds in (1, 21, 1, 3600):
            await self.step(seconds)
        await unit.report()
        sent = len(unit.commands)
        await unit.report(mode="off", extras={"clean": False})
        await self.step()
        await self.step(1)
        self.assertEqual((unit.commands[sent:], await self.held(unit)), ([], {}))

    async def test_a_waiting_setting_of_aux_does_not_wait_either(self):
        unit = await self.unit()
        await self.rule(unit, at="07:00", actions={"target": 20})
        await unit.report(mode="off", extras={"clean": True})
        await self.at(4, 7)
        await unit.report(mode="cool", extras={"clean": False})
        await self.step(1)
        self.assertEqual(unit.commands, [{"target": 20}])

    async def test_other_units_still_wait_ten_minutes(self):
        unit, _, sent = await self.run_clean(caps("Haier", clean_extra=False, clean_command=True), "self_clean")
        self.assertEqual(sent, [])
        self.clock.now += 601
        await unit.report()
        await self.step()
        self.assertEqual(unit.commands[-1]["mode"], "heat")


if __name__ == "__main__":
    unittest.main()
