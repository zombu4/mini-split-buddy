# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Notices: on the website, by mail and by Web Push."""
import unittest

from tests.apphelper import PASSWORD, AppCase
from tests.test_mail import Recorder
from msbweb import data, webpush

ENDPOINT = "https://web.push.apple.com/QGv1"
# RFC 8291, section 5 and appendix A.
PLAIN = b"When I grow up, I want to be a watermelon"
AUTH = "BTBZMqHH6r4Tts7J_aSIgg"
UA_PUBLIC = "BCVxsr7N_eNgVRqvHtD0zTZsEc6-VV-JvLexhqUzORcxaOzi6-AYWXvTBHm4bjyPjs7Vd8pZGH6SRpkNtoIAiw4"
AS_PRIVATE = "yfWPiYE-n46HLnH0KqZOF1fJJU3MYrct3AELtAQ-oRw"
SALT = "DGv6ra1nlYgDCS1FRnbzlw"
BODY = ("DGv6ra1nlYgDCS1FRnbzlwAAEABBBP4z9KsN6nGRTbVYI_c7VJSPQTBtkgcy27mlmlMoZIIgDll6e3vCYLocInmYWAmS6TlzAC8wEqKK6PBru3jl"
        "7A_yl95bQpu6cVPTpK4Mqgkf1CXztLVBSt2Ks3oZwbuwXPXLWyouBWLVWGNWQexSgSxsj_Qulcy4a-fN")


class Encryption(unittest.TestCase):
    def test_the_rfc_example(self):
        made = webpush.encrypt(PLAIN, UA_PUBLIC, AUTH, salt=webpush.decode(SALT),
                               sender=webpush._private(AS_PRIVATE))
        self.assertEqual(webpush.encode(made), BODY)

    def test_the_addresses_that_are_taken(self):
        for good in (ENDPOINT, "https://fcm.googleapis.com/fcm/send/a", "https://x.notify.windows.com/w",
                     "https://updates.push.services.mozilla.com/wpush/v2/a", "https://web.push.apple.com:443/a"):
            with self.subTest(good=good):
                self.assertIsNotNone(webpush.check_endpoint(good))
        for bad in ("http://web.push.apple.com/a", "https://example.org/a", "https://push.apple.com.example.org/a",
                    "https://evilpush.apple.com.evil/a", "https://notfcm.googleapis.com/a",
                    "https://user@web.push.apple.com/a", "https://web.push.apple.com:8443/a",
                    "https://127.0.0.1/a", "https://web.push.apple.com/a b", "https://evil.org\\@web.push.apple.com/",
                    "x" * 600, None):
            with self.subTest(bad=bad):
                self.assertIsNone(webpush.check_endpoint(bad))

    def test_keys(self):
        self.assertTrue(webpush.check_keys(UA_PUBLIC, AUTH))
        self.assertFalse(webpush.check_keys(UA_PUBLIC, AUTH + "AAAA"))
        self.assertFalse(webpush.check_keys("B" * 87, AUTH))


class Notices(AppCase):
    async def asyncSetUp(self):
        await super().asyncSetUp()
        self.user = await self.sign_in("alice")
        self.posts, self.status = [], 201

        async def post(url, body, headers):
            self.posts.append((str(url), body, headers))
            return self.status

        self.services.webpush.post = post
        self.ref, self.stored = None, 0

    async def subscribe(self, user=None, endpoint=ENDPOINT, auth=AUTH):
        return await (user or self.user).call("POST", "/api/v1/push/subscriptions",
                                              {"endpoint": endpoint, "p256dh": UA_PUBLIC, "auth": auth,
                                               "enroll": True})

    async def deliver(self, text="hello", channels=None):
        """A stored notice of a dongle, delivered."""
        if self.ref is None:
            _, self.ref = await self.dongle(self.user)
        self.stored += 1
        note = await data.add_outbox(self.db, self.user.id, self.ref, f"test:{self.stored}", text,
                                     channels, 0)
        self.services.notifier.entry(note)
        await self.services.settle()

    async def count(self):
        return len(await data.push_subscriptions(self.db, self.user.id))

    async def test_the_account_s_switches_and_a_rule_s_own(self):
        self.assertEqual((await self.subscribe()).status, 200)
        await self.deliver()                            # the defaults
        seen = await (await self.user.call("GET", "/api/v1/notices")).json()
        self.assertEqual([n["text"] for n in seen["notices"]], ["unit: hello"])
        await self.deliver("only push", ["push"])
        self.assertEqual(len((await (await self.user.call("GET", "/api/v1/notices")).json())["notices"]), 1)
        self.assertTrue(self.posts[-1][2]["Authorization"].startswith("vapid t="))
        self.assertEqual(self.posts[-1][2]["Content-Encoding"], "aes128gcm")
        self.assertEqual(self.mailer.sent, [])          # no mail account

    async def test_mail_only_to_a_confirmed_address(self):
        self.services.notifier.mailer = mailer = Recorder()
        await self.deliver(channels=["mail"])
        self.assertEqual(mailer.sent, [])
        await self.db.execute("UPDATE accounts SET email_confirmed = 1 WHERE id = %s", (self.user.id,))
        await self.deliver(channels=["mail"])
        self.assertEqual(len(mailer.sent), 1)

    async def test_mail_cannot_be_switched_on_without_mail(self):
        response = await self.user.call("PATCH", "/api/v1/automation-settings", {"notify_mail": True})
        self.assertEqual(response.status, 409)

    async def test_a_service_that_says_gone_loses_the_subscription(self):
        await self.subscribe()
        self.status = 410
        await self.deliver(channels=["push"])
        self.assertEqual(await self.count(), 0)

    async def test_sign_out_and_password_change_remove_the_subscriptions(self):
        await self.subscribe()
        await self.user.call("DELETE", "/api/v1/session")
        self.assertEqual(await self.count(), 0)
        again = await self.sign_in("bertha")
        await self.subscribe(again)
        response = await again.call("PATCH", "/api/v1/account",
                                    {"password": PASSWORD, "new_password": "a different long one"})
        self.assertEqual(response.status, 200)
        self.assertEqual(await data.push_subscriptions(self.db, again.id), [])

    async def test_an_ended_sign_in_is_not_pushed_to(self):
        await self.subscribe()
        await self.db.execute("DELETE FROM sessions WHERE account_id = %s", (self.user.id,))
        await self.deliver(channels=["push"])
        self.assertEqual((self.posts, await self.count()), ([], 1))     # kept, for the next sign-in

    async def test_an_address_moves_only_with_its_keys(self):
        await self.subscribe()
        other = await self.sign_in("bob")
        self.assertEqual((await self.subscribe(other, auth="A" * 22)).status, 409)
        self.assertEqual(await self.count(), 1)
        self.assertEqual((await self.subscribe(other)).status, 200)
        self.assertEqual(await self.count(), 0)

    async def test_eight_at_most_and_a_bad_address(self):
        for n in range(8):
            self.assertEqual((await self.subscribe(endpoint=f"{ENDPOINT}{n}")).status, 200)
        self.assertEqual((await self.subscribe(endpoint=ENDPOINT + "9")).status, 409)
        self.assertEqual((await self.subscribe(endpoint="https://example.org/a")).status, 400)

    async def test_the_key_is_made_once(self):
        first = await (await self.user.call("GET", "/api/v1/push/key")).json()
        second = await (await self.user.call("GET", "/api/v1/push/key")).json()
        self.assertEqual(first, second)
        row = await self.db.fetchone("SELECT value FROM settings WHERE name = 'vapid_key'")
        self.assertNotIn(row["value"], str(first))

    async def test_send_a_test_and_its_limit(self):
        await self.subscribe()
        for _ in range(5):
            response = await self.user.call("POST", "/api/v1/push/test")
            self.assertEqual((await response.json())["sent"], 1)
        self.assertEqual((await self.user.call("POST", "/api/v1/push/test")).status, 429)

    async def test_notices_are_seen_and_kept_for_thirty_days(self):
        number = await data.add_notice(self.db, self.user.id, None, "old", 1)
        await data.add_notice(self.db, self.user.id, None, "new", 40 * 86400)
        self.assertEqual([n["text"] for n in await data.notices(self.db, self.user.id, 40 * 86400)], ["new"])
        await self.user.call("POST", "/api/v1/notices/seen", {"up_to": number + 1})
        self.assertTrue((await data.notices(self.db, self.user.id, 40 * 86400))[0]["seen"])


if __name__ == "__main__":
    unittest.main()
