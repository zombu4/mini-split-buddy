# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Ownership in the data module, the schema's cascades, and what the administrator's queries return."""
import unittest

import pymysql

from tests import SERVER, dbfixture
from msbweb import admin_data, data


class Data(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.fx = await dbfixture.Fixture().start()
        self.db = self.fx.db
        self.a = await self.fx.account("alice")
        self.b = await self.fx.account("bob")
        _, self.b_ref = await self.fx.dongle(self.b, "bob's unit")

    async def asyncTearDown(self):
        await self.fx.stop()

    async def test_foreign_dongle_is_not_found(self):
        self.assertIsNone(await data.dongle(self.db, self.a, self.b_ref))
        self.assertEqual(await data.dongles(self.db, self.a), [])
        self.assertEqual(await data.rename_dongle(self.db, self.a, self.b_ref, "mine"), 0)
        self.assertEqual(await data.delete_dongle_row(self.db, self.a, self.b_ref), 0)
        self.assertEqual((await data.dongle(self.db, self.b, self.b_ref)).name, "bob's unit")

    async def test_cascade_on_account_delete(self):
        await self.db.execute("DELETE FROM accounts WHERE id = %s", (self.b,))
        self.assertIsNone(await self.db.fetchone("SELECT ref FROM devices WHERE ref = %s", (self.b_ref,)))

    async def test_audit_outlives_account(self):
        await admin_data.add_audit(self.db, {"id": self.a, "user": "alice"}, "delete",
                                   {"id": self.b, "user": "bob"}, 1, "192.0.2.1")
        await self.db.execute("DELETE FROM accounts WHERE id = %s", (self.b,))
        rows = await admin_data.audit_before(self.db, None)
        self.assertEqual([(r["action"], r["target"]) for r in rows], [("delete", "bob")])

    async def test_admin_rows_hold_no_dongle_name_login_or_state(self):
        accounts = await admin_data.accounts_after(self.db, 0)
        self.assertEqual(set(accounts[0]), {"id", "user", "email", "confirmed", "disabled", "admin", "created",
                                            "last_sign_in", "dongles", "blocked"})
        self.assertEqual([row["dongles"] for row in accounts], [0, 1])
        await self.db.execute("UPDATE devices SET standing_block = TRUE WHERE ref = %s", (self.b_ref,))
        blocked = await admin_data.blocked(self.db)
        self.assertEqual(blocked, [{"ref": self.b_ref, "account": self.b, "until": None}])

    async def test_app_user_cannot_create_table(self):
        with self.assertRaises(pymysql.err.OperationalError):
            await self.db.execute("CREATE TABLE extra (n INT)")

    async def test_second_schema_step_on_a_database_with_accounts(self):
        """As on an installed server: accounts from before the step are not pending, and a cut run can repeat it."""
        text = (SERVER / "schema" / "002.sql").read_text(encoding="utf-8")
        async with self.fx.admin.cursor() as cursor:
            await cursor.execute("ALTER TABLE accounts DROP COLUMN signup_pending")
            await cursor.execute("DELETE FROM schema_version WHERE version = 2")
            for statement in dbfixture.statements(text):
                await cursor.execute(statement)
            await cursor.execute("DELETE FROM schema_version WHERE version = 2")   # cut before it recorded itself
            for statement in dbfixture.statements(text):
                await cursor.execute(statement)
        self.assertEqual(await self.db.fetch("SELECT signup_pending FROM accounts"), [{"signup_pending": 0}] * 2)
        self.assertEqual(await self.versions(), [1, 2, 3, 4, 5, 6, 7, 8, 9])

    async def test_third_schema_step_on_a_database_with_accounts(self):
        """Accounts from before the step show Fahrenheit and keep their data; a cut run can repeat it."""
        text = (SERVER / "schema" / "003.sql").read_text(encoding="utf-8")
        before = await self.db.fetch("SELECT id, username, email, password_hash, created FROM accounts ORDER BY id")
        async with self.fx.admin.cursor() as cursor:
            await cursor.execute("ALTER TABLE accounts DROP COLUMN temp_unit")
            await cursor.execute("DELETE FROM schema_version WHERE version = 3")
            for statement in dbfixture.statements(text):
                await cursor.execute(statement)
            await cursor.execute("DELETE FROM schema_version WHERE version = 3")   # cut before it recorded itself
            for statement in dbfixture.statements(text):
                await cursor.execute(statement)
        self.assertEqual(await self.db.fetch("SELECT temp_unit FROM accounts"), [{"temp_unit": "F"}] * 2)
        self.assertEqual(
            await self.db.fetch("SELECT id, username, email, password_hash, created FROM accounts ORDER BY id"), before)
        self.assertEqual(await self.versions(), [1, 2, 3, 4, 5, 6, 7, 8, 9])

    async def test_fifth_schema_step_on_a_database_with_accounts(self):
        """The automations: accounts keep their data and start with website notices only; a cut run can repeat it."""
        text = (SERVER / "schema" / "005.sql").read_text(encoding="utf-8")
        before = await self.db.fetch("SELECT id, username, email, password_hash, created FROM accounts ORDER BY id")
        async with self.fx.admin.cursor() as cursor:
            for table in ("push_subscriptions", "user_notices", "automation_pending", "automations",
                          "dongle_settings"):
                await cursor.execute(f"DROP TABLE {table}")
            for column in ("timezone", "latitude", "longitude", "notify_web", "notify_push", "notify_mail"):
                await cursor.execute(f"ALTER TABLE accounts DROP COLUMN {column}")
            await cursor.execute("DELETE FROM schema_version WHERE version = 5")
            for statement in dbfixture.statements(text):
                await cursor.execute(statement)
            await cursor.execute("DELETE FROM schema_version WHERE version = 5")   # cut before it recorded itself
            for statement in dbfixture.statements(text):
                await cursor.execute(statement)
        self.assertEqual(await self.db.fetch("SELECT notify_web, notify_push, notify_mail, timezone FROM accounts"),
                         [{"notify_web": 1, "notify_push": 0, "notify_mail": 0, "timezone": None}] * 2)
        self.assertEqual(
            await self.db.fetch("SELECT id, username, email, password_hash, created FROM accounts ORDER BY id"), before)
        self.assertEqual(await self.versions(), [1, 2, 3, 4, 5, 6, 7, 8, 9])

    async def seed_waiting(self):
        """One waiting setting of bob's unit, with its value, due time, send count, sequence and clean step."""
        rule = await self.db.insert("INSERT INTO automations (account_id, ref, name, body) VALUES (%s, %s, 'n', '{}')",
                                    (self.b, self.b_ref))
        row = {"ref": self.b_ref, "field": "self_clean", "value": "true", "automation_id": rule, "due": 1800000000,
               "position": 3, "only_power": "off", "sent_seq": 77, "sent_at": 1800000005, "sends": 2,
               "step": "settle", "step_at": 1800000006}
        await self.db.execute(f"INSERT INTO automation_pending ({', '.join(row)}) "
                              f"VALUES ({', '.join(['%s'] * len(row))})", tuple(row.values()))
        return row

    async def run_step(self, number, undo):
        """Takes the step back, then applies it twice: the second time as after a run cut before it recorded itself."""
        text = (SERVER / "schema" / f"{number:03}.sql").read_text(encoding="utf-8")
        async with self.fx.admin.cursor() as cursor:
            for statement in undo:
                await cursor.execute(statement)
            for _ in range(2):
                await cursor.execute(f"DELETE FROM schema_version WHERE version = {number}")
                for statement in dbfixture.statements(text):
                    await cursor.execute(statement)

    async def test_sixth_schema_step_can_be_repeated_and_keeps_what_waits(self):
        """Putting a unit back after a self clean: longer setting names and the state before the clean."""
        row = await self.seed_waiting()
        await self.run_step(6, ("ALTER TABLE automation_pending DROP COLUMN before_state",
                                "ALTER TABLE automation_pending MODIFY field VARCHAR(16) NOT NULL"))
        columns = await self.db.fetch("SHOW COLUMNS FROM automation_pending WHERE Field IN ('field', 'before_state')")
        self.assertEqual([(c["Field"], c["Type"]) for c in columns],
                         [("field", "varchar(32)"), ("before_state", "text")])
        after = await self.db.fetch("SELECT * FROM automation_pending")
        self.assertEqual([{k: r[k] for k in row} for r in after], [row])
        self.assertIsNone(after[0]["before_state"])
        self.assertEqual(await self.versions(), [1, 2, 3, 4, 5, 6, 7, 8, 9])

    async def test_seventh_schema_step_can_be_repeated_and_keeps_what_waits(self):
        """What must be known after a restart: the last switch of a unit and the last sight of a running clean."""
        row = await self.seed_waiting()
        await self.db.execute("INSERT INTO dongle_settings (ref, run_seconds, clean_seen) VALUES (%s, 90, 1800000001)",
                              (self.b_ref,))
        # Cleans that run during the upgrade: one noted since it started, one whose note is of an earlier clean.
        _, noted = await self.fx.dongle(self.b, "noted")
        _, earlier = await self.fx.dongle(self.b, "earlier")
        for ref, clean_seen, started in ((noted, 1800000900, 1800000000), (earlier, 1799990000, 1800000000)):
            await self.db.execute("INSERT INTO dongle_settings (ref, clean_seen) VALUES (%s, %s)", (ref, clean_seen))
            await self.db.execute(
                "INSERT INTO automation_pending (ref, field, value, automation_id, due, position, step, step_at) "
                "VALUES (%s, 'self_clean', 'true', %s, 1800000000, 1, 'running', %s)",
                (ref, row["automation_id"], started))
        await self.run_step(7, ("ALTER TABLE automation_pending DROP COLUMN observed_at",
                                "ALTER TABLE dongle_settings DROP COLUMN switched_at",
                                "ALTER TABLE dongle_settings DROP COLUMN manual"))
        seen = await self.db.fetch("SELECT ref, observed_at FROM automation_pending WHERE step = 'running'")
        self.assertEqual({r["ref"]: r["observed_at"] for r in seen},
                         {noted: 1800000900, earlier: 1800000000})
        await self.db.execute("DELETE FROM automation_pending WHERE step = 'running'")
        after = await self.db.fetch("SELECT * FROM automation_pending")
        self.assertEqual([{k: r[k] for k in row} for r in after], [row])
        self.assertIsNone(after[0]["observed_at"])
        # A dongle from before the step: when it was last switched is not known (-1), also where nothing was stored.
        self.assertEqual(await self.db.fetch("SELECT run_seconds, clean_seen, switched_at, manual FROM "
                                             "dongle_settings WHERE ref = %s", (self.b_ref,)),
                         [{"run_seconds": 90, "clean_seen": 1800000001, "switched_at": -1, "manual": None}])
        self.assertEqual(await self.db.fetch("SELECT switched_at FROM dongle_settings WHERE ref = %s", (noted,)),
                         [{"switched_at": -1}])
        await self.db.execute("DELETE FROM dongle_settings")
        await self.db.execute("INSERT INTO dongle_settings (ref) VALUES (%s)", (self.b_ref,))
        self.assertEqual(await self.db.fetch("SELECT switched_at FROM dongle_settings"), [{"switched_at": None}])
        self.assertEqual(await self.versions(), [1, 2, 3, 4, 5, 6, 7, 8, 9])

    async def test_seventh_schema_step_takes_a_midea_clean_for_45_minutes(self):
        """A note an hour after a Midea clean started is of another clean; for an AUX one it still counts."""
        row = await self.seed_waiting()
        refs = {}
        for protocol in ("Midea", "AUX"):
            _, ref = await self.fx.dongle(self.b, protocol)
            refs[protocol] = ref
            await self.db.execute("INSERT INTO dongle_settings (ref, clean_seen, caps) VALUES (%s, %s, %s)",
                                  (ref, 1800003600, '{"protocol":"%s"}' % protocol))
            await self.db.execute(
                "INSERT INTO automation_pending (ref, field, value, automation_id, due, position, step, step_at) "
                "VALUES (%s, 'self_clean', 'true', %s, 1800000000, 1, 'running', 1800000000)",
                (ref, row["automation_id"]))
        await self.run_step(7, ("ALTER TABLE automation_pending DROP COLUMN observed_at",
                                "ALTER TABLE dongle_settings DROP COLUMN switched_at",
                                "ALTER TABLE dongle_settings DROP COLUMN manual"))
        seen = await self.db.fetch("SELECT ref, observed_at FROM automation_pending WHERE step = 'running'")
        self.assertEqual({r["ref"]: r["observed_at"] for r in seen},
                         {refs["Midea"]: 1800000000, refs["AUX"]: 1800003600})

    async def versions(self):
        return [row["version"] for row in await self.db.fetch("SELECT version FROM schema_version ORDER BY version")]


if __name__ == "__main__":
    unittest.main()
