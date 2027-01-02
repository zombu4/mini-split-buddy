# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Reset and confirmation with a mailer that records instead of sending."""
import re
import time
import unittest

from tests import dbfixture
from msbweb import config, data, mail, security

SMTP = config.Mail("smtp.example.org", 587, "starttls", "u", "p", "noreply@example.org")


class Recorder(mail.Mailer):
    def __init__(self, settings=SMTP):
        super().__init__(settings)
        self.sent = []

    async def send(self, to, subject, text):
        if not self.available:
            raise mail.Unavailable()
        self.sent.append((to, subject, text))

    def token(self, kind):
        """The token of the last link of that kind."""
        for _, _, text in reversed(self.sent):
            found = re.search(rf"#{kind}=([0-9a-f]{{64}})", text)
            if found:
                return found.group(1)
        raise AssertionError(f"no {kind} link was sent")


class Mail(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.fx = await dbfixture.Fixture().start()
        self.db = self.fx.db
        self.account = await self.fx.account("carol")
        self.flow = mail.Accounts("web.example.org")

    async def asyncTearDown(self):
        await self.fx.stop()

    async def test_without_mail(self):
        mailer = Recorder(None)
        for address in ("carol@example.org", "nobody@example.org"):
            with self.assertRaises(mail.Unavailable):
                await self.flow.request_reset(self.db, mailer, address)
        self.assertFalse(await self.flow.send_confirmation(self.db, mailer, self.account))
        self.assertEqual(await self.flow.change_email(self.db, mailer, self.account, "new@example.org"), "changed")
        row = await data.account(self.db, self.account)
        self.assertEqual((row["email"], row["email_confirmed"]), ("new@example.org", False))
        self.assertEqual(mailer.sent, [])

    async def test_mail_set_later_confirms_first_then_resets(self):
        mailer = Recorder()
        await self.flow.request_reset(self.db, mailer, "Carol@Example.org ")
        self.assertIsNone(await self.flow.apply_reset(self.db, mailer.token("confirm"), "x" * 12))
        self.assertEqual(await self.flow.apply_confirm(self.db, mailer.token("confirm")), self.account)
        await security.create_session(self.db, self.account)
        await security.create_app_token(self.db, self.account, "phone")
        await self.flow.request_reset(self.db, mailer, "carol@example.org")
        token = mailer.token("reset")
        self.assertEqual(await self.flow.apply_reset(self.db, token, "another long one"), self.account)
        self.assertIsNone(await self.flow.apply_reset(self.db, token, "another long one"))
        self.assertEqual(await self.db.fetch("SELECT 1 FROM sessions"), [])
        self.assertEqual(await data.tokens(self.db, self.account), [])
        self.assertTrue(security.verify_password(await data.password_hash(self.db, self.account),
                                                 "another long one"))
        self.assertIn("https://web.example.org/", mailer.sent[-1][2])

    async def test_lifetimes(self):
        mailer = Recorder()
        await self.db.execute("UPDATE accounts SET email_confirmed = TRUE")
        now = int(time.time())
        await self.flow.request_reset(self.db, mailer, "carol@example.org")
        row = await self.db.fetchone("SELECT expiry FROM mail_tokens WHERE purpose = 'reset'")
        self.assertAlmostEqual(row["expiry"] - now, 3600, delta=5)
        await self.db.execute("UPDATE mail_tokens SET expiry = %s", (now - 1,))
        self.assertIsNone(await self.flow.apply_reset(self.db, mailer.token("reset"), "x" * 12))
        await self.db.execute("UPDATE accounts SET email_confirmed = FALSE")
        await self.flow.send_confirmation(self.db, mailer, self.account)
        row = await self.db.fetchone("SELECT expiry FROM mail_tokens WHERE purpose = 'confirm'")
        self.assertAlmostEqual(row["expiry"] - now, 7 * 86400, delta=5)

    async def test_new_address_only_after_confirmation_from_it(self):
        mailer = Recorder()
        self.assertEqual(await self.flow.change_email(self.db, mailer, self.account, "new@example.org"), "pending")
        self.assertEqual(mailer.sent[-1][0], "new@example.org")
        self.assertEqual((await data.account(self.db, self.account))["email"], "carol@example.org")
        await self.flow.apply_confirm(self.db, mailer.token("confirm"))
        row = await data.account(self.db, self.account)
        self.assertEqual((row["email"], row["email_confirmed"]), ("new@example.org", True))

    async def test_unknown_address_sends_nothing_and_answers_the_same(self):
        mailer = Recorder()
        self.assertIsNone(await self.flow.request_reset(self.db, mailer, "nobody@example.org"))
        self.assertEqual(mailer.sent, [])


if __name__ == "__main__":
    unittest.main()
