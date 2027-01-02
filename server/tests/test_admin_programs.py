# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""msb-release, msb-signup and msb-totp, their SQL run by the mariadb client on a throwaway database."""
import asyncio
import getpass
import os
import pathlib
import re
import tempfile
import unittest

from tests import dbfixture, fakebroker, fakerun
from msbsetup import common, maintain, steps
from msbweb import data, devices, security

MAC = "a4:cf:12:00:11:22"
SERVER = pathlib.Path(__file__).resolve().parents[1]


class Runner(common.Runner):
    """mariadb runs for real, against the fixture's database; systemctl is only recorded."""

    def __init__(self, fixture):
        self.fixture, self.calls = fixture, []

    def run(self, argv, input=None, env=None):
        self.calls.append(list(argv))
        if argv[0] != "mariadb":
            return common.Result()
        real = ["mariadb", "--batch", "--skip-column-names", "--socket=" + self.fixture.socket,
                "--user=" + os.environ.get("MSB_TEST_DB_ADMIN", getpass.getuser()), self.fixture.name]
        return super().run(real, input=input,
                           env={"MYSQL_PWD": os.environ.get("MSB_TEST_DB_ADMIN_PASSWORD", "")})


class Programs(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.fx = await dbfixture.Fixture().start()
        self.db = self.fx.db
        self.runner = Runner(self.fx)
        # The programs take the upgrade lock under /run: a folder of the test's own stands for the server's root.
        self.root = tempfile.TemporaryDirectory()
        self.addCleanup(self.root.cleanup)

    async def asyncTearDown(self):
        await self.fx.stop()

    async def run_program(self, step, answers=None):
        ctx = steps.Run(answers=common.Answers(), runner=self.runner, root=self.root.name,
                        io=fakerun.FakeIO(answers))
        return await asyncio.to_thread(step, ctx), ctx

    def stops_and_starts(self):
        return [argv[1:] for argv in self.runner.calls if argv[0] == "systemctl"]

    def test_login_name_is_the_one_the_dongle_makes(self):
        # A vector of the firmware's own test of cloudLoginName.
        source = (SERVER.parent / "test/native/test_cloud_id.cpp").read_text()
        mac, name = re.search(r'login\(0x[^\n]*"([0-9a-f]{12})", "([0-9a-f]{32})"\)', source).groups()
        self.assertEqual(maintain.dongle_login(mac), name)
        self.assertEqual(maintain.dongle_login(":".join(re.findall("..", mac)).upper()), name)
        self.assertEqual(maintain.dongle_login(name.upper()), name)
        for bad in ("", "a4:cf:12:00:11", "zz" * 6, "' OR 1=1"):
            with self.assertRaises(common.Stop):
                maintain.dongle_login(bad)

    async def test_release_then_reconcile_frees_the_dongle(self):
        owner = await self.fx.account("alice")
        login = maintain.dongle_login(MAC)
        await self.fx.dongle(owner, login=login)
        broker = fakebroker.FakeBroker()
        await broker.start()
        await broker.add_dongle(login, "x")
        done, ctx = await self.run_program(lambda c: maintain.release(c, MAC), {"Release": ""})
        self.assertEqual((done, self.stops_and_starts()), (False, []))
        self.assertIn("alice", ctx.io.asked[0])
        done, _ = await self.run_program(lambda c: maintain.release(c, MAC), {"Release": "y"})
        self.assertTrue(done)
        self.assertEqual(self.stops_and_starts(), [["stop", "msb-web"], ["start", "msb-web"]])
        row = await self.db.fetchone("SELECT admin_id, admin_user, action, target_user, address FROM audit")
        self.assertEqual(row, {"admin_id": 0, "admin_user": "console", "action": "release",
                               "target_user": "alice", "address": "console"})
        await devices.Devices(self.db, broker).reconcile()
        self.assertIsNone(await devices.Devices(self.db, broker).row_by_login(login))
        self.assertNotIn(login, broker.clients)

    async def test_release_of_an_unknown_dongle_changes_nothing(self):
        done, _ = await self.run_program(lambda c: maintain.release(c, MAC))
        self.assertEqual((done, self.stops_and_starts()), (False, []))

    async def test_release_from_an_accounts_list(self):
        owner = await self.fx.account("alice")
        login = "5a" * 16   # a random login name: no MAC gives it
        await self.fx.dongle(owner, "Hall unit", login=login)
        done, ctx = await self.run_program(lambda c: maintain.release_account(c, "alice"), {"Which number": ""})
        self.assertEqual((done, self.stops_and_starts()), (False, []))
        self.assertTrue(any("Hall unit" in line and login in line for line in ctx.io.said), ctx.io.said)
        done, _ = await self.run_program(lambda c: maintain.release_account(c, "alice"),
                                         {"Which number": "1", "Release": "y"})
        self.assertTrue(done)
        row = await self.db.fetchone("SELECT state FROM devices WHERE id = UNHEX(%s)", (login,))
        self.assertEqual(row["state"], "removing")

    async def test_release_from_an_account_without_a_dongle(self):
        await self.fx.account("bob")
        for user in ("bob", "nobody", "x' OR '1'='1"):
            done, _ = await self.run_program(lambda c: maintain.release_account(c, user))
            self.assertEqual((done, self.stops_and_starts()), (False, []), user)

    async def test_signup_switch(self):
        await data.set_signup(self.db, False)
        for what, expected in (("status", False), ("on", True), ("status", True), ("off", False)):
            state, _ = await self.run_program(lambda c: maintain.signup_switch(c, what))
            self.assertEqual((state, await data.signup_open(self.db)), (expected, expected), what)

    async def test_totp_off_touches_the_administrator_alone(self):
        admin, other = await self.fx.account("root", admin=True), await self.fx.account("alice")
        for account in (admin, other):
            await self.db.execute("UPDATE accounts SET totp_secret = %s, totp_last_step = 1 WHERE id = %s",
                                  (b"s" * 20, account))
            await self.db.execute("INSERT INTO recovery_codes VALUES (%s, %s)", (account, b"h" * 32))
            await security.create_session(self.db, account)
            await security.create_app_token(self.db, account, "phone")
        await data.count_wrong_code(self.db, admin, 1000)
        await self.run_program(maintain.totp_off)
        self.assertEqual(await data.totp(self.db, admin), (None, None))
        self.assertEqual(await data.totp(self.db, other), (b"s" * 20, 1))
        for table in ("recovery_codes", "sessions", "app_tokens"):
            self.assertEqual([r["account_id"] for r in await self.db.fetch(f"SELECT account_id FROM {table}")],
                             [other], table)
        self.assertEqual(await data.wrong_codes_today(self.db, admin, 1000), 0)


class Schema(unittest.IsolatedAsyncioTestCase):
    async def test_step_4_can_be_repeated(self):
        fx = await dbfixture.Fixture().start(signup=False)
        try:
            self.assertFalse(await data.signup_open(fx.db))
            text = (SERVER / "schema/004.sql").read_text(encoding="utf-8")
            async with fx.admin.cursor() as cursor:
                await cursor.execute(f"USE {fx.name}")
                await cursor.execute("DELETE FROM schema_version WHERE version = 4")
                await cursor.execute("UPDATE settings SET value = 'on'")
                for statement in dbfixture.statements(text):
                    await cursor.execute(statement)
            self.assertTrue(await data.signup_open(fx.db))   # a second run does not close what was opened
        finally:
            await fx.stop()


if __name__ == "__main__":
    unittest.main()
