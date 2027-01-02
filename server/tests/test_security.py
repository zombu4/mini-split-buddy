# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Input rules, password hashing, and how long sessions and app tokens live."""
import unittest

from tests import dbfixture
from msbweb import db as dbmod, security


class Rules(unittest.TestCase):
    def test_username(self):
        for good in ("abc", "A.b_c-9", "x" * 32):
            self.assertTrue(security.valid_username(good), good)
        for bad in ("ab", "x" * 33, "a b", "a@b", "äbc", None, 5):
            self.assertFalse(security.valid_username(bad), repr(bad))

    def test_password_length(self):
        self.assertFalse(security.valid_password("x" * 11))
        self.assertTrue(security.valid_password("x" * 12))
        self.assertTrue(security.valid_password("x" * 128))
        self.assertFalse(security.valid_password("x" * 129))

    def test_email(self):
        self.assertEqual(security.normal_email("Bob@Example.org "), "bob@example.org")
        self.assertTrue(security.valid_email("bob@example.org"))
        for bad in ("bob", "bob@", "@example.org", "a b@example.org", "bob@example", "a@b.c\nBcc: x@y.z"):
            self.assertFalse(security.valid_email(bad), repr(bad))

    def test_password_hash(self):
        stored = security.hash_password("correct horse battery")
        self.assertTrue(stored.startswith("$argon2id$"))
        self.assertTrue(security.verify_password(stored, "correct horse battery"))
        self.assertFalse(security.verify_password(stored, "wrong horse battery"))
        self.assertFalse(security.verify_password("not a hash", "correct horse battery"))


class Stored(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.fx = await dbfixture.Fixture().start()
        self.db = self.fx.db
        self.account = await self.fx.account("Bob")

    async def asyncTearDown(self):
        await self.fx.stop()

    async def test_name_and_address_collide_without_case(self):
        with self.assertRaises(dbmod.Duplicate):
            await self.fx.account("bob")

    async def test_session_ends_after_idle_and_life(self):
        cookie, csrf = await security.create_session(self.db, self.account, now=1000)
        found = await security.session_from_cookie(self.db, cookie, now=1000 + security.SESSION_IDLE - 1)
        self.assertEqual((found["account_id"], found["csrf"]), (self.account, csrf))
        self.assertIsNone(await security.session_from_cookie(
            self.db, cookie, now=1000 + 2 * security.SESSION_IDLE - 1))
        cookie, _ = await security.create_session(self.db, self.account, now=0)
        step = security.SESSION_IDLE - 1
        for at in range(step, security.SESSION_LIFE, step):
            self.assertIsNotNone(await security.session_from_cookie(self.db, cookie, now=at))
        self.assertIsNone(await security.session_from_cookie(self.db, cookie, now=security.SESSION_LIFE))

    async def test_token_ends_after_idle_and_life(self):
        token = await security.create_app_token(self.db, self.account, "phone", now=0)
        self.assertIsNotNone(await security.account_from_bearer(self.db, token, now=security.TOKEN_IDLE - 1))
        self.assertIsNone(await security.account_from_bearer(self.db, token, now=2 * security.TOKEN_IDLE))
        token = await security.create_app_token(self.db, self.account, "phone", now=0)
        step = security.TOKEN_IDLE - 1
        for at in range(step, security.TOKEN_LIFE, step):
            self.assertIsNotNone(await security.account_from_bearer(self.db, token, now=at))
        self.assertIsNone(await security.account_from_bearer(self.db, token, now=security.TOKEN_LIFE))

    async def test_disabled_account_has_no_session(self):
        cookie, _ = await security.create_session(self.db, self.account)
        await self.db.execute("UPDATE accounts SET disabled = TRUE WHERE id = %s", (self.account,))
        self.assertIsNone(await security.session_from_cookie(self.db, cookie))


if __name__ == "__main__":
    unittest.main()
