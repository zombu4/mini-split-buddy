# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Regression tests for the open findings of the 57th review of the server. Where an order matters it is set at the
lock boundary or by a gate."""
import asyncio
import pathlib
import re
import time
import unittest
from unittest import mock

from tests import SERVER, fakerun
from tests.apphelper import AppCase
from tests.autohelper import stamp
from tests.test_automations import CleanReports
from tests.test_review25 import Case, arrivals
from tests.test_review33 import Installed
from msbweb import data, db as dbmod, limits, locks
from msbsetup import backup, common, maintain, steps, upgrade


class ReportBeforeTheCommandLeft(Case):
    """Original 10: a report that came while the command still waited for its lock confirms nothing."""

    async def test_only_a_report_after_the_publication_confirms(self):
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
                await unit.report(target=22)
        await self.engine.settle()
        await self.services.store.drain()
        await self.step(1)
        self.assertEqual((unit.commands, await self.held(unit)), ([{"target": 22}], {"target": 22}))
        await unit.report(target=22)
        await self.step(1)
        self.assertEqual(await self.held(unit), {})


class Running(Case):
    report = CleanReports.report
    started = CleanReports.started

    async def running(self, kind):
        unit, number = await self.started(kind)
        await self.report(unit, kind, "off", True)
        await self.step(2)
        self.assertEqual((await self.row(unit))["step"], "running")
        return unit, number


class SightStoredAtTheIntake(Running):
    """New 6: the sight of a running clean is on its row without a pass of the engine, and is not lost with a write."""

    async def test_no_pass_is_needed(self):
        unit, _ = await self.running("Midea")
        self.clock.now += 18
        await self.report(unit, "Midea", "off", True)
        self.assertEqual((await self.row(unit))["observed_at"], int(self.clock.now))

    async def test_a_failed_write_is_done_again(self):
        unit, _ = await self.running("AUX")
        before = (await self.row(unit))["observed_at"]
        self.clock.now += 18
        seen = int(self.clock.now)
        failing = mock.AsyncMock(side_effect=dbmod.Unavailable[2]("down"))
        with mock.patch.object(data, "note_clean_running", failing), self.assertLogs(level="WARNING"):
            await self.report(unit, "AUX", "off", True)
        self.assertEqual((await self.row(unit))["observed_at"], before)
        await self.engine._store_positive()
        self.assertEqual((await self.row(unit))["observed_at"], seen)


class MideaTakesFortyFiveMinutes(Running):
    """New Important 4: a clean seen an hour after a Midea one started is another clean."""

    async def back(self, unit, at, clean):
        self.clock.now = at
        unit.send("online", b"1")
        unit.send("caps", unit.caps)
        await self.report(unit, "Midea", "off", clean)

    async def test_the_later_clean_is_not_stored_and_restores_nothing(self):
        unit, number = await self.running("Midea")
        held = await self.row(unit)
        await unit.offline()
        await self.back(unit, held["step_at"] + 3600, True)
        self.assertLess((await self.row(unit))["observed_at"], held["step_at"] + 2700)
        await self.report(unit, "Midea", "off", False)
        await self.step()
        self.assertEqual((await self.held(unit, number))["last_result"], "the end of the self clean was not seen")

    async def test_a_time_stored_under_the_longer_limit_is_not_believed(self):
        unit, number = await self.running("Midea")
        held = await self.row(unit)
        await self.db.execute("UPDATE automation_pending SET observed_at = %s WHERE ref = %s AND field = 'self_clean'",
                              (held["step_at"] + 3600, unit.ref))
        await unit.offline()
        await self.back(unit, held["step_at"] + 3700, False)
        await self.step()
        self.assertEqual((await self.held(unit, number))["last_result"], "the end of the self clean was not seen")


class Reading:
    def __init__(self):
        self.got = []

    async def send_json(self, message):
        self.got.append(message)

    async def close(self, *args, **kwargs):
        pass


class OnlineUnderWayWhenTheBrokerGoes(Case):
    """New Important 1 (original 8): nothing of the former session follows the notice of the disconnect."""

    async def test_no_stale_notice_and_no_stale_report(self):
        unit = await self.unit(online=False)
        reader = Reading()
        await self.services.hub.attach(reader, self.user.id)
        await self.services.hub.watch(reader, unit.ref)
        await self.services.hub.settle()
        reader.got.clear()
        real, entered, go = data.set_last_seen, asyncio.Event(), asyncio.Event()

        async def gated(*args):
            entered.set()
            await go.wait()
            return await real(*args)

        with mock.patch.object(data, "set_last_seen", gated):
            unit.send("state", unit.state)
            await entered.wait()
            self.broker.go_down()
            await asyncio.gather(*list(self.services.store._tasks), return_exceptions=True)
            go.set()
            await self.services.store.drain()
        await self.services.hub.settle()
        self.assertEqual([(m["type"], m["data"]) for m in reader.got], [("online", False)])
        row = await data.dongle(self.db, self.user.id, unit.ref)
        self.assertFalse(self.services.store.online(row))
        self.assertFalse(self.engine.reachable(row))
        self.assertNotIn(unit.ref, self.engine._seen)


class StaleTab(AppCase):
    """Original 11: the page binds what it sends to the account's number (tests/check_pages.js holds the page)."""

    async def test_the_session_names_the_account_by_its_number(self):
        user = await self.sign_in("alice")
        document = await (await user.call("GET", "/api/v1/session")).json()
        self.assertEqual((document["account"], document["user"]), (user.id, "alice"))


class BlockedStartUp(AppCase):
    """Suggestion 1 and new Important 2: a start-up that cannot finish is not a working version."""

    def prepare(self):
        self.broker.failing_calls = {"listClients"}

    async def test_the_installer_does_not_take_it(self):
        await asyncio.sleep(1.5)
        response = await self.client.get("/api/v1/health")
        self.assertEqual(response.status, 200)
        body = await response.text()
        self.assertIs((await response.json())["ready"], False)
        ctx = mock.Mock()
        ctx.runner.run.return_value = common.Result(0, body)
        self.assertFalse(steps.healthy(ctx, tries=3, wait=0, ready_tries=3))


class Readiness(unittest.TestCase):
    def ask(self, *answers, **limits_):
        ctx = mock.Mock()
        ctx.runner.run.side_effect = list(answers)
        return steps.healthy(ctx, wait=0, **limits_), ctx.runner.run.call_count

    def test_it_waits_for_ready(self):
        busy = common.Result(0, '{"ok": true, "ready": false}')
        done = common.Result(0, '{"ok": true, "ready": true}')
        down = common.Result(22, "", "503")
        self.assertEqual(self.ask(down, busy, busy, done, tries=2, ready_tries=5), (True, 4))
        self.assertEqual(self.ask(busy, busy, busy, tries=2, ready_tries=3), (False, 3))
        self.assertEqual(self.ask(down, down, tries=2), (False, 2))


class UpgradeAlone(Installed):
    """Original 4: while an upgrade runs, nothing it could undo is changed by another program."""

    def test_the_operator_programs_refuse(self):
        ctx = self.new_run()
        refused = []

        def during():
            for what in (lambda: maintain.signup_switch(ctx, "off"), lambda: maintain.totp_off(ctx),
                         lambda: maintain.set_mail(ctx, off=True), lambda: backup.restore_here(ctx, "/nowhere")):
                try:
                    what()
                except common.Stop as stop:
                    refused.append(str(stop))
            return backup.make(ctx.runner, ctx.root)

        self.machine.sql.clear()
        self.apply(ctx, make_backup=during)
        self.assertEqual(len(refused), 4)
        self.assertTrue(all("nothing was changed" in text for text in refused), refused)
        self.assertEqual([sql for sql in self.machine.sql if "'signup', 'off'" in sql or "totp_secret = NULL" in sql],
                         [])
        maintain.signup_switch(ctx, "off")                  # the lock is given back

    def test_a_release_is_refused_too(self):
        ctx = self.new_run()
        with common.exclusive(ctx.root), mock.patch.object(steps, "mariadb", return_value="1\talice"), \
                mock.patch.object(maintain.questions, "yes", return_value=True), self.assertRaises(common.Stop):
            maintain.release(ctx, "ab" * 16)
        self.assertNotIn(("systemctl", "stop", "msb-web"), self.ran())

    def test_a_snapshot_that_fails_starts_the_old_version(self):
        """New Important 3."""
        ctx = self.new_run()
        self.machine.sql.clear()
        with mock.patch.object(upgrade, "snapshot", side_effect=OSError("unreadable")), self.assertRaises(OSError):
            self.apply(ctx)
        self.assertEqual(self.ran()[-1], ("systemctl", "start", "msb-web"))
        self.assertEqual([sql for sql in self.machine.sql if "DROP DATABASE" in sql], [])

    def test_a_hand_edited_broker_without_retain_stops_the_upgrade(self):
        ctx = self.new_run()
        text = self.machine.get(common.MOSQUITTO_CONF).replace("retain_available true", "retain_available false")
        self.machine.put(common.MOSQUITTO_CONF, text)
        with self.assertRaises(common.Stop):
            self.apply(ctx)
        self.assertEqual(self.machine.get(common.MOSQUITTO_CONF), text)


class UnfinishedSchema(unittest.TestCase):
    """Original 5: only a database that holds nothing but what the schema put there is made anew."""

    def dropped(self, tables, filled=(), restore=None):
        asked = []

        def mariadb(ctx, sql, database=None):
            asked.append(sql)
            if sql.startswith("SHOW TABLES LIKE"):
                return ""
            if sql.startswith("SHOW TABLES"):
                return "".join(t + "\n" for t in tables)
            if sql.startswith("SELECT EXISTS"):
                return "1\n" if any(f"FROM {t}" in sql for t in filled) else "0\n"
            return ""

        ctx = mock.Mock(package=str(fakerun.FIXTURES.parent.parent), restore=restore)
        ctx.manifest.has = lambda kind, name: (kind, name) == ("database", "msb")
        with mock.patch.object(steps, "mariadb", mariadb), mock.patch.object(steps, "schema_files", return_value=[]):
            try:
                steps.apply_schema(ctx)
            except common.Stop:
                pass
        return any("DROP DATABASE" in sql for sql in asked)

    def test_what_may_be_made_anew(self):
        self.assertTrue(self.dropped(["accounts", "settings"]))
        self.assertFalse(self.dropped(["accounts", "accounts_2026"]))
        self.assertFalse(self.dropped(["accounts", "Accounts"]))
        self.assertFalse(self.dropped(["accounts", "settings"], filled=["settings"]))
        self.assertFalse(self.dropped(["accounts", "audit"], filled=["audit"]))
        self.assertFalse(self.dropped(["accounts"], restore="/etc/msb-cloud/restore"))

    def test_the_closed_sign_up_is_the_only_row_of_the_schema(self):
        asked = []

        def mariadb(ctx, sql, database=None):
            asked.append(sql)
            return "settings\n" if sql.startswith("SHOW") else "0\n"

        with mock.patch.object(steps, "mariadb", mariadb):
            self.assertFalse(steps.holds_data(mock.Mock()))
        self.assertIn("WHERE NOT (name = 'signup' AND value = 'off')", asked[-1])

    def test_every_table_of_the_schema_is_named(self):
        made = set()
        for file in sorted(pathlib.Path(SERVER, "schema").glob("*.sql")):
            made |= set(re.findall(r"CREATE TABLE (?:IF NOT EXISTS )?([a-z_]+)", file.read_text(encoding="utf-8")))
        self.assertEqual(made, set(steps.SCHEMA_TABLES))


class MaintenanceSideBySide(AppCase):
    """Suggestion 2: watch renewals and commands while the paced sweep, the reconcile and a burst of reports run."""

    async def test_neither_waits_for_the_fleet(self):
        count = limits.number("dongles_per_server")      # the design limit
        user = await self.sign_in("alice")
        logins = [f"{n:08x}" + "0" * 24 for n in range(count)]
        async with self.db.transaction() as tx:
            for login in logins:
                await tx.execute("INSERT INTO devices (id, ref, account_id, state, created) "
                                 "VALUES (UNHEX(%s), %s, %s, 'linked', 0)", (login, login[:16], user.id))
        for login in logins:
            self.broker.clients[login] = {"password": "x", "enabled": True}
            self.broker.roles.add("d-" + login)
        services, store = self.services, self.services.store
        while not services.ready:
            await asyncio.sleep(0.01)
        reader = Reading()
        await services.hub.attach(reader, user.id)
        await services.hub.watch(reader, logins[0][:16])
        publish = self.broker.publish
        watches = []

        def answering(topic, payload):
            publish(topic, payload)
            if topic == f"msb/d/{logins[0]}/down/watch":
                watches.append(payload)
            if topic == f"msb/d/{logins[0]}/down/cmd":
                ref = re.search(rb'"ref":"([0-9a-f]+)"', payload).group(1).decode()
                asyncio.get_running_loop().call_soon(
                    self.broker.deliver, f"msb/d/{logins[0]}/up/result",
                    ('{"ref":"%s","status":200}' % ref).encode())

        self.broker.publish = answering
        store.hello_interval = 0.02                         # the sweep takes 10 s and more
        self.broker.go_down()
        self.broker.come_up()                               # sweep and reconcile start
        self.broker.deliver(f"msb/d/{logins[0]}/up/online", b"1")
        await store.drain()
        for login in logins[1:]:
            for kind, value in (("online", b"1"), ("caps", b'{"protocol":"AUX"}'),
                                ("state", b'{"valid":true,"link":true}')):
                self.broker.deliver(f"msb/d/{login}/up/{kind}", value)
        self.assertGreater(store.queued(), 0)               # the burst still waits
        published = len(watches)
        began = time.monotonic()
        status, _ = await services.commands.send(user.id, logins[0][:16], {"target": 20})
        commanded = time.monotonic() - began
        await store.watch_once()
        self.assertGreater(len(watches), published)         # the renewal left, amid the sweep
        renewed = time.monotonic() - began
        self.assertFalse(store._sweep.done())
        self.assertEqual(status, 200)
        self.assertLess(commanded, 5)
        self.assertLess(renewed, 30)                        # a watch of 60 s is renewed every 30


if __name__ == "__main__":
    unittest.main()
