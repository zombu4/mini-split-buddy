# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The administrator's second factor: the codes of RFC 6238, and turning it on, using it and turning it off."""
import time
import unittest
from unittest import mock

from tests.apphelper import ORIGIN, PASSWORD, AppCase
from msbweb import data, limits, security, totp

ADMIN = "/api/v1/admin/"
RFC_SECRET = b"12345678901234567890"


class Codes(unittest.TestCase):
    def test_rfc_6238_vectors(self):
        for when, code in ((59, "94287082"), (1111111109, "07081804"), (1111111111, "14050471"),
                           (1234567890, "89005924"), (2000000000, "69279037"), (20000000000, "65353130")):
            self.assertEqual(totp.code(RFC_SECRET, when // 30, digits=8), code)

    def test_one_step_either_side(self):
        now = 1000 * 30 + 5
        for step in (999, 1000, 1001):
            self.assertEqual(totp.match(RFC_SECRET, totp.code(RFC_SECRET, step), now), step)
        for step in (998, 1002):
            self.assertIsNone(totp.match(RFC_SECRET, totp.code(RFC_SECRET, step), now))
        for bad in ("", "12345", "1234567", "abcdef", "\u0661" * 6):
            self.assertIsNone(totp.match(RFC_SECRET, bad, now))

    def test_recovery_codes_and_link(self):
        codes = totp.new_recovery_codes()
        self.assertEqual((len(codes), len(set(codes)), {len(c) for c in codes}), (10, 10, {16}))
        typed = codes[0][:4].lower() + " - " + codes[0][4:]
        self.assertEqual(totp.recovery_hash(typed), totp.recovery_hash(codes[0]))
        self.assertIn("otpauth://totp/Mini%20Split%20Buddy:boss?secret=" + totp.text_of(RFC_SECRET),
                      totp.link(RFC_SECRET, "boss"))


class SecondFactor(AppCase):
    async def asyncSetUp(self):
        await super().asyncSetUp()
        self.admin = await self.sign_in("root", admin=True)

    async def secret(self):
        return (await self.db.fetchone("SELECT totp_secret FROM accounts WHERE id = %s",
                                       (self.admin.id,)))["totp_secret"]

    def code(self, secret, ahead=0):
        return totp.code(secret, int(time.time()) // 30 + ahead)

    async def enrol(self):
        """Turns the factor on with the code of the step before, so that later ones are still unused."""
        started = await (await self.admin.call("POST", ADMIN + "totp/start", {"password": PASSWORD})).json()
        secret, _ = self.services.totp_pending[self.admin.id]
        self.assertEqual(started["secret"], totp.text_of(secret))
        response = await self.admin.call("POST", ADMIN + "totp/confirm", {"code": self.code(secret, -1)})
        self.assertEqual(response.status, 200)
        return secret, (await response.json())["recovery"]

    async def post_session(self, **more):
        response = await self.client.post("/api/v1/session", headers={"Origin": ORIGIN},
                                          json={"user": "root", "password": PASSWORD, **more})
        document = await response.json()
        self.client.session.cookie_jar.clear()
        return response.status, document

    async def test_enrol_ends_other_sign_ins_and_keeps_this_one(self):
        other, _ = await security.create_session(self.db, self.admin.id)
        token = await security.create_app_token(self.db, self.admin.id, "phone")
        self.assertIsNone(await self.secret())
        secret, codes = await self.enrol()
        self.assertEqual((await self.secret(), len(codes)), (secret, 10))
        self.assertIsNone(await security.session_from_cookie(self.db, other))
        self.assertIsNone(await security.account_from_bearer(self.db, token))
        account = await (await self.admin.call("GET", "/api/v1/account")).json()
        self.assertTrue(account["totp"])

    async def test_turning_it_on_ends_waiting_link_lines(self):
        response = await self.admin.call("POST", "/api/v1/claims", {})
        ref = (await response.json())["ref"]
        self.assertIn(ref, {c.ref for c in self.services.claims.waiting.values()})
        await self.enrol()
        self.assertNotIn(ref, {c.ref for c in self.services.claims.waiting.values()})

    async def guess(self, code="000000x"):
        """One wrong code, as if from a new address after the 15 minutes were over."""
        for limit in (self.services.signin_address, self.services.signin_account, self.services.second_factor):
            limit._events.clear()
        self.services.slowdown = limits.Slowdown()
        return (await self.post_session(code=code))[0]

    async def test_a_recovery_code_passes_the_short_limit(self):
        _, codes = await self.enrol()
        for _ in range(5):
            self.services.second_factor.add(self.admin.id, time.monotonic())
        self.assertEqual((await self.post_session(code="123456"))[0], 429)
        self.assertEqual((await self.post_session(code=codes[0].lower()))[0], 200)

    async def test_the_day_has_a_limit_that_is_told_and_recovery_passes_it(self):
        secret, codes = await self.enrol()
        self.assertEqual([await self.guess() for _ in range(30)], [401] * 30)
        self.services.second_factor._events.clear()
        self.assertEqual(await self.guess(self.code(secret)), 429)
        row = await self.db.fetchone("SELECT value FROM settings WHERE name = %s",
                                     ("totp_wrong_%d" % self.admin.id,))
        self.assertEqual(row["value"].split(":")[1], "30")   # kept in the database: a restart does not empty it
        self.assertEqual((await self.post_session(code=codes[0]))[0], 200)
        account = await (await self.admin.call("GET", "/api/v1/session")).json()
        self.assertIn("second-factor-guessing", [n["id"] for n in account["notices"]])
        # A day later time codes count again.
        with mock.patch.object(data, "DAY", 0):
            self.assertEqual((await self.post_session(code=self.code(secret)))[0], 200)

    async def test_sign_in_asks_for_the_code_and_takes_it_once(self):
        secret, codes = await self.enrol()
        self.assertEqual(await self.post_session(), (401, {"error": "code_needed"}))
        self.assertEqual(await self.post_session(app="phone"), (401, {"error": "code_needed"}))
        self.assertEqual(await self.post_session(code="000000x"), (401, {"error": "wrong code"}))
        good = self.code(secret)
        self.assertEqual((await self.post_session(code=good))[0], 200)
        self.assertEqual(await self.post_session(code=good), (401, {"error": "wrong code"}))   # no replay
        status, document = await self.post_session(code=self.code(secret, 1), app="phone")
        self.assertEqual((status, "token" in document), (200, True))
        self.assertEqual((await self.post_session(code=codes[0]))[0], 200)
        self.assertEqual(await self.post_session(code=codes[0]), (401, {"error": "wrong code"}))
        self.assertEqual(len(await self.db.fetch("SELECT 1 FROM recovery_codes")), 9)

    async def test_codes_are_limited_for_the_account(self):
        await self.enrol()

        async def attempt():
            # As if every try came from another address.
            self.services.signin_address._events.clear()
            self.services.signin_account._events.clear()
            self.services.slowdown = limits.Slowdown()
            return (await self.post_session(code="NOTACODE"))[0]

        statuses = [await attempt(), await attempt(), await attempt(), await attempt(), await attempt(),
                    await attempt()]
        self.assertEqual(statuses, [401, 401, 401, 401, 401, 429])

    async def test_a_session_and_password_cannot_replace_it(self):
        secret, _ = await self.enrol()
        response = await self.admin.call("POST", ADMIN + "totp/start", {"password": PASSWORD})
        self.assertEqual(response.status, 409)
        response = await self.admin.call("POST", ADMIN + "totp/confirm", {"code": self.code(secret)})
        self.assertEqual(response.status, 409)
        self.assertEqual(await self.secret(), secret)

    async def test_off_needs_password_and_code(self):
        secret, _ = await self.enrol()
        for body in ({"password": PASSWORD}, {"password": PASSWORD, "code": "no"},
                     {"password": "wrong password", "code": self.code(secret)}):
            self.assertEqual((await self.admin.call("POST", ADMIN + "totp/off", body)).status, 403, body)
        response = await self.admin.call("POST", ADMIN + "totp/off", {"password": PASSWORD, "code": self.code(secret)})
        self.assertEqual(response.status, 200)
        self.assertIsNone(await self.secret())
        self.assertEqual((await self.post_session())[0], 200)

    async def test_wrong_first_codes_are_limited(self):
        await self.admin.call("POST", ADMIN + "totp/start", {"password": PASSWORD})
        for expected in (403, 403, 403, 403, 403, 429):
            response = await self.admin.call("POST", ADMIN + "totp/confirm", {"code": "x"})
            self.assertEqual(response.status, expected)

    async def test_routes_do_not_exist_for_others(self):
        user = await self.sign_in("alice")
        for path in ("totp/start", "totp/confirm", "totp/off"):
            response = await user.call("POST", ADMIN + path, {"password": PASSWORD})
            self.assertEqual((response.status, await response.text()), (404, "web"), path)


if __name__ == "__main__":
    unittest.main()
