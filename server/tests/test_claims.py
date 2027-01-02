# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Link lines, claims and the dongle's request, with a broker in memory."""
import asyncio
import hashlib
import json
import unittest
import unittest.mock

from tests import dbfixture, fakebroker
from tests.test_mail import Recorder
from msbweb import claims, devices, enrol, limits, mail

LOGIN, SECRET = "ab" * 16, "cd" * 32
OTHER_SECRET = "ef" * 32


class Token(unittest.TestCase):
    def test_form_and_hash(self):
        token, hashed = claims.new_token()
        self.assertRegex(token, r"\A[A-Z2-7]{25}[AEIMQUY4]\Z")
        self.assertEqual(claims.token_hash(token), hashed)
        self.assertEqual(claims.token_hash(token.lower()), hashed)
        # The hash is of the 16 bytes the characters stand for: the same as the dongle's test token 00..0f.
        self.assertEqual(claims.token_hash("AAAQEAYEAUDAOCAJBIFQYDIOB4"), hashlib.sha256(bytes(range(16))).hexdigest())
        for bad in ("A" * 25, "A" * 27, "A" * 25 + "B", "A" * 25 + "1", "A" * 25 + " ", "\u0131" * 26, None, 7):
            self.assertIsNone(claims.token_hash(bad), repr(bad))

    def test_link_line_has_seven_parts(self):
        self.assertEqual(claims.link_line("msb1;d.example.org;8883;8884;KEY", "T"), "msb2;d.example.org;8883;8884;KEY;;T")
        self.assertEqual(claims.link_line("msb1;d.example.org;8883;8884;KEY;SPARE\n", "T"),
                         "msb2;d.example.org;8883;8884;KEY;SPARE;T")
        key = "K" * 122 + "=="
        longest = claims.link_line(f"msb1;{'a' * 64};65535;65535;{key};{key}", claims.new_token()[0])
        self.assertEqual(len(longest), 358)


class Claiming(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.fx = await dbfixture.Fixture().start()
        self.db = self.fx.db
        self.broker = fakebroker.FakeBroker()
        await self.broker.start()
        self.devices = devices.Devices(self.db, self.broker)
        self.devices.unlink_wait = 0
        self.mailer = Recorder(None)
        self.now = 1000.0
        self.claims = claims.Claims(self.db, self.devices, self.mailer, mail.Accounts("web.example.org"),
                                    clock=lambda: self.now)
        self.devices.forget_listeners.append(self.claims.forget)
        self.devices.refuse_claims = self.claims.end_for_account
        self.enrol = enrol.Enrol(self.claims)
        self.account = await self.fx.account("owner")

    async def asyncTearDown(self):
        await self.claims.settle()
        await self.fx.stop()

    async def signup(self, user="newbie", email="new@example.org", address="192.0.2.1"):
        return await self.claims.add_signup(user, email, "hash", address,
                                            limits.network_prefix(address.split("/")[0]))

    async def add(self, account=None, session=b"s1"):
        return await self.claims.add_dongle(account or self.account, session)

    def request(self, token, login=LOGIN, secret=SECRET):
        status, answer = self.enrol.handle(
            json.dumps({"v": 2, "id": login, "secret": secret, "token": token}).encode())
        self.assertEqual(status, 200)
        return answer

    async def linked(self, token, login=LOGIN, secret=SECRET):
        """The dongle's first request, the binding, and its next request."""
        self.assertEqual(self.request(token, login, secret), {"state": "waiting"})
        await self.claims.settle()
        return self.request(token, login, secret)

    async def rows(self):
        return await self.db.fetch("SELECT ref, account_id, state FROM devices")

    async def users(self):
        return [r["username"] for r in await self.db.fetch("SELECT username FROM accounts ORDER BY id")]

    async def test_add_a_dongle(self):
        ref, token = await self.add()
        self.assertEqual(self.claims.status(ref), {"state": "waiting", "text": None})
        self.assertEqual(await self.linked(token), {"state": "done", "account": "owner"})
        self.assertEqual(self.claims.status(ref)["state"], "done")
        rows = await self.rows()
        self.assertEqual([(r["account_id"], r["state"]) for r in rows], [(self.account, "linked")])
        self.assertEqual(self.claims.claim(ref).dongle, rows[0]["ref"])
        self.assertEqual(self.broker.clients[LOGIN]["password"], SECRET)

    async def test_sign_up_makes_the_account_when_a_dongle_links(self):
        ref, token = await self.signup()
        self.assertEqual(await self.users(), ["owner"])
        self.assertEqual(await self.linked(token), {"state": "done", "account": "newbie"})
        self.assertEqual(await self.users(), ["owner", "newbie"])
        self.assertIsNotNone(self.claims.claim(ref).created_account)

    async def test_repeat_is_done_and_any_other_use_is_refused(self):
        _, token = await self.add()
        done = await self.linked(token)
        self.now += 1700
        self.assertEqual(self.request(token), done)
        used = {"state": "refused", "reason": "used"}
        self.assertEqual(self.request(token, login="12" * 16), used)
        self.assertEqual(self.request(token, secret=OTHER_SECRET), used)
        self.assertEqual(self.request(token.lower()), done)
        self.now += 100
        self.assertEqual(self.request(token), {"state": "refused", "reason": "unknown"})

    async def test_unknown_and_expired(self):
        self.assertEqual(self.request(claims.new_token()[0]), {"state": "refused", "reason": "unknown"})
        ref, token = await self.signup()
        self.now += 1799
        self.assertEqual(self.claims.status(ref)["state"], "waiting")
        self.now += 1
        self.assertEqual(self.claims.status(ref), {"state": "refused", "text": claims.UNMATCHED})
        self.assertEqual(self.request(token), {"state": "refused", "reason": "expired"})
        self.assertEqual(await self.users(), ["owner"])

    async def test_add_again_replaces_the_waiting_line(self):
        first, old = await self.add()
        second, new = await self.add(session=b"s2")
        self.assertEqual(self.claims.status(first), {"state": "refused", "text": claims.REPLACED})
        self.assertEqual(self.claims.status(second)["state"], "waiting")
        self.assertEqual(self.request(old), {"state": "refused", "reason": "expired"})
        self.assertEqual((await self.linked(new))["state"], "done")

    async def test_taken_name_and_address(self):
        # A line for every valid form; the refusal comes after the dongle links, one text for name and address.
        for number, (settings, user, email) in enumerate(((None, "OWNER", "new@example.org"),
                                                           (None, "newbie", "owner@example.org"),
                                                           ("smtp", "newbie", "owner@example.org"))):
            self.mailer.settings = settings
            ref, token = await self.signup(user=user, email=email)
            secret = f"{number:064x}"
            self.assertEqual(await self.linked(token, secret=secret), {"state": "refused", "reason": "expired"})
            self.assertEqual(self.claims.status(ref), {"state": "refused", "text": claims.NOT_CREATED})
            self.assertEqual(self.request(token, secret=OTHER_SECRET), {"state": "refused", "reason": "expired"})
        self.assertEqual([m[0] for m in self.mailer.sent], ["owner@example.org"])
        self.assertEqual(await self.users(), ["owner"])
        self.assertEqual(await self.db.fetch("SELECT at FROM signup_log"), [])   # the place is given back

    async def refused_probe(self, number, address):
        _, token = await self.signup(user="owner", email=f"p{number}@example.org", address=address)
        await self.linked(token, login=f"{number:032x}")

    async def test_refused_sign_ups_are_counted_apart(self):
        for number in range(3):
            await self.refused_probe(number, "192.0.2.1")
        with self.assertRaises(claims.Refused) as caught:
            await self.signup(address="192.0.2.1")
        self.assertEqual(caught.exception.text, claims.DAILY)
        for number in range(3, 20):
            await self.refused_probe(number, f"198.51.{number}.1")
        # Twenty refusals: an address that had one waits, one that had none still makes an account.
        with self.assertRaises(claims.Refused) as caught:
            await self.signup(address="198.51.5.1")
        self.assertEqual(caught.exception.text, claims.DAILY_SERVER)
        _, token = await self.signup(address="203.0.113.1")
        self.assertEqual((await self.linked(token, login="77" * 16))["state"], "done")
        self.now += 86400
        await self.signup(user="later", email="l@example.org", address="192.0.2.1")

    async def test_refused_sign_ups_are_counted_by_network(self):
        # One IPv6 /48 holds 65536 addresses as limits.client_key counts them: together they get three.
        for number in range(3):
            await self.refused_probe(number, f"2001:db8:1:{number}::/64")
        with self.assertRaises(claims.Refused) as caught:
            await self.signup(address="2001:db8:1:ffff::/64")
        self.assertEqual(caught.exception.text, claims.DAILY)
        await self.signup(address="2001:db8:2::/64")

    async def test_the_notice_mail_holds_nobody_up(self):
        release, asked = asyncio.Event(), []

        async def blocked(to, subject, text):
            asked.append(to)
            await release.wait()

        self.mailer.settings = "smtp"
        with unittest.mock.patch.object(self.mailer, "send", blocked):
            ref, token = await self.signup(user="newbie", email="owner@example.org")
            self.assertEqual(self.request(token), {"state": "waiting"})
            _, other = await self.signup(user="second", email="s@example.org", address="192.0.2.2")
            self.assertEqual(self.request(other, login="12" * 16, secret=OTHER_SECRET), {"state": "waiting"})
            try:
                for _ in range(500):
                    if self.claims.status(ref)["state"] == "refused" and "second" in await self.users() \
                            and not self.claims.in_progress:
                        break
                    await asyncio.sleep(0.01)
                self.assertEqual(self.claims.status(ref), {"state": "refused", "text": claims.NOT_CREATED})
                self.assertEqual(self.request(other, login="12" * 16, secret=OTHER_SECRET),
                                 {"state": "done", "account": "second"})
                self.assertEqual((asked[0], release.is_set()), ("owner@example.org", False))
            finally:
                release.set()
                await self.claims.settle()

    async def test_a_failed_binding_leaves_the_token_unused(self):
        refs = [await self.fx.dongle(self.account, f"d{n}") for n in range(limits.number("dongles_per_account"))]
        ref, token = await self.add()
        self.assertEqual(await self.linked(token), {"state": "refused", "reason": "busy"})
        self.assertEqual(self.claims.status(ref),
                         {"state": "waiting", "text": "this account has 20 dongles; remove one first"})
        await self.devices.remove(self.account, refs[0][1])
        # The line pasted again: a new secret, the same token.
        self.assertEqual(await self.linked(token, secret=OTHER_SECRET), {"state": "done", "account": "owner"})

    async def test_broker_down(self):
        ref, token = await self.signup()
        self.broker.failing = True
        self.assertEqual(await self.linked(token), {"state": "refused", "reason": "busy"})
        self.assertEqual(self.claims.status(ref), {"state": "waiting", "text": claims.FAILED})
        self.assertEqual(await self.users(), ["owner"])
        self.broker.failing = False
        self.assertEqual(await self.linked(token, secret=OTHER_SECRET), {"state": "done", "account": "newbie"})

    async def test_tokens_end_with_their_authority(self):
        for end in (lambda: self.claims.end_for_account(self.account), lambda: self.claims.end_for_credential(b"s1")):
            ref, token = await self.add()
            end()
            self.assertEqual(self.claims.status(ref), {"state": "refused", "text": claims.ENDED})
            self.assertEqual(self.request(token), {"state": "refused", "reason": "expired"})
        # While the binding runs: it does not happen.
        ref, token = await self.add()
        self.assertEqual(self.request(token), {"state": "waiting"})
        self.claims.end_for_account(self.account)
        await self.claims.settle()
        self.assertEqual(self.claims.status(ref)["state"], "refused")
        self.assertEqual(self.request(token), {"state": "refused", "reason": "expired"})
        self.assertEqual(await self.rows(), [])
        _, other = await self.signup()
        self.claims.end_for_account(self.account)
        self.assertEqual((await self.linked(other))["state"], "done")

    async def test_slow_binding_finishes_without_the_caller(self):
        self.broker.delay = 1
        ref, token = await self.add()
        self.assertEqual(self.request(token), {"state": "waiting"})
        await asyncio.sleep(0.5)
        self.assertEqual(self.request(token), {"state": "waiting"})
        self.assertEqual(self.request(token, login="12" * 16), {"state": "refused", "reason": "used"})
        await self.claims.settle()
        self.assertEqual(self.request(token)["state"], "done")
        self.assertEqual(self.claims.status(ref)["state"], "done")

    async def test_repeat_during_the_binding_is_answered_as_the_first(self):
        self.broker.delay = 0.3
        ref, token = await self.signup()
        first = self.request(token)
        await asyncio.sleep(0.1)
        self.assertEqual(first, {"state": "waiting"})
        self.assertEqual(self.request(token), first)
        await self.claims.settle()
        self.assertEqual(self.request(token), {"state": "done", "account": "newbie"})
        self.assertEqual([c for c, _ in self.broker.calls].count("add"), 1)
        self.assertEqual(self.claims.status(ref)["state"], "done")

    async def test_the_same_person_replaces_their_waiting_sign_up(self):
        first, old = await self.signup()
        for user, email in (("newbie", "other@example.org"), ("other", "new@example.org")):
            with self.assertRaises(claims.Refused) as caught:
                await self.signup(user=user, email=email)
            self.assertEqual(caught.exception.http_status, 429)
        self.assertEqual(self.claims.status(first)["state"], "waiting")
        _, new = await self.signup(user="NewBie")
        self.assertEqual(self.claims.status(first), {"state": "refused", "text": claims.REPLACED})
        self.assertEqual(self.request(old), {"state": "refused", "reason": "expired"})
        self.assertEqual((await self.linked(new))["state"], "done")

    async def test_cancel_is_for_a_waiting_sign_up_alone(self):
        ref, token = await self.signup()
        self.assertTrue(self.claims.cancel(ref))
        self.assertEqual(self.claims.status(ref), {"state": "refused", "text": claims.CANCELLED})
        self.assertEqual(self.request(token), {"state": "refused", "reason": "expired"})
        self.assertFalse(self.claims.cancel(ref))
        added, _ = await self.add()
        self.assertFalse(self.claims.cancel(added))
        self.assertEqual(self.claims.status(added)["state"], "waiting")
        ref, token = await self.signup()
        self.assertEqual(self.request(token), {"state": "waiting"})
        with self.assertRaises(claims.Refused) as caught:
            self.claims.cancel(ref)
        self.assertEqual(caught.exception.http_status, 409)
        await self.claims.settle()
        self.assertEqual(self.claims.status(ref)["state"], "done")
        self.assertFalse(self.claims.cancel(ref))

    async def test_an_account_that_could_not_be_dropped_is_dropped_later(self):
        execute = self.db.execute

        async def no_delete(sql, args=()):
            if sql.startswith("DELETE FROM accounts"):
                raise ConnectionError("gone")
            return await execute(sql, args)

        for later in ("purge", "signup"):
            _, token = await self.signup()
            self.broker.failing, self.db.execute = True, no_delete
            self.assertEqual((await self.linked(token, secret=OTHER_SECRET))["reason"], "busy")
            await self.claims.drop_leftovers()
            self.assertEqual(await self.users(), ["owner", "newbie"])
            self.broker.failing, self.db.execute = False, execute
            self.now += 1800
            if later == "purge":
                await self.claims.drop_leftovers()
            else:
                await self.signup()   # the leftover of that name goes
            self.assertEqual(await self.users(), ["owner"])

    async def test_a_leftover_with_a_linked_dongle_stays(self):
        other = await self.fx.account("kept")
        await self.fx.dongle(other)
        await self.claims._drop(other)
        self.assertEqual(await self.users(), ["owner", "kept"])

    async def pending(self):
        rows = await self.db.fetch("SELECT username FROM accounts WHERE signup_pending ORDER BY id")
        return [row["username"] for row in rows]

    async def age(self):
        """Every account is as old as a token may get."""
        await self.db.execute("UPDATE accounts SET created = created - %s", (claims.TOKEN_LIFE,))

    async def test_a_sign_up_cut_by_a_restart_is_removed(self):
        _, token = await self.signup(user="whole", email="w@example.org", address="a1")
        self.assertEqual((await self.linked(token, login="cd" * 16))["state"], "done")
        _, token = await self.signup()
        self.broker.delay = 30
        self.request(token)
        while await self.users() != ["owner", "whole", "newbie"]:
            await asyncio.sleep(0.01)
        # The web app stops here: nothing of the binding's own clean-up runs, and its memory is gone.
        async def stopped(account_id):
            pass

        self.claims._drop = stopped
        for task in list(self.claims._tasks):
            task.cancel()
        await asyncio.gather(*list(self.claims._tasks), return_exceptions=True)
        self.broker.delay = 0
        restarted = claims.Claims(self.db, self.devices, self.mailer, mail.Accounts("web.example.org"))
        self.assertEqual(await self.pending(), ["newbie"])
        await restarted.drop_leftovers()
        self.assertEqual(await self.users(), ["owner", "whole", "newbie"])   # not yet as old as a token may get
        await self.age()
        await restarted.drop_leftovers()
        self.assertEqual(await self.users(), ["owner", "whole"])

    async def test_a_pending_account_that_gets_a_dongle_stays(self):
        account = await self.fx.account("late")
        await self.db.execute("UPDATE accounts SET signup_pending = TRUE WHERE id = %s", (account,))
        _, token = await self.add(account)
        self.assertEqual((await self.linked(token))["state"], "done")
        self.assertEqual(await self.pending(), [])
        await self.db.execute("DELETE FROM devices")
        await self.age()
        await self.claims.drop_leftovers()
        self.assertEqual(await self.users(), ["owner", "late"])

    async def test_a_failed_request_keeps_the_link_to_the_other_account(self):
        _, token = await self.add()
        await self.linked(token)
        before = await self.rows()
        _, token = await self.signup()
        self.broker.failing_calls = {"password", "add", "delete"}
        self.assertEqual((await self.linked(token, secret=OTHER_SECRET))["reason"], "busy")
        self.assertEqual(await self.rows(), before)
        self.assertEqual(self.broker.clients[LOGIN]["password"], SECRET)
        self.assertEqual(await self.users(), ["owner"])

    async def test_password_change_ends_the_sign_up_session(self):
        ref, token = await self.signup()
        self.assertEqual((await self.linked(token))["state"], "done")
        claim = self.claims.claim(ref)
        self.assertFalse(claim.signed_in)
        self.claims.end_for_account(claim.created_account)
        self.assertTrue(claim.signed_in)

    async def test_a_failed_new_line_keeps_the_old_link(self):
        _, token = await self.add()
        await self.linked(token)
        before = await self.rows()
        _, token = await self.add()
        self.broker.failing = True
        self.assertEqual((await self.linked(token, secret=OTHER_SECRET))["reason"], "busy")
        self.assertEqual(await self.rows(), before)
        self.assertEqual(self.broker.clients[LOGIN]["password"], SECRET)

    async def test_waiting_limits_are_counted_apart(self):
        await self.signup()
        with self.assertRaises(claims.Refused) as caught:
            await self.signup(user="second", email="s@example.org")
        self.assertEqual(caught.exception.http_status, 429)
        # The total does not stop a replacement.
        with unittest.mock.patch.dict(limits.LIMITS, {"signups_waiting_total": ("max", 1)}):
            await self.signup()
        for n in range(limits.number("signups_waiting_total") - 1):
            await self.signup(user=f"u{n:04}", email=f"u{n}@example.org", address=f"a{n}")
        with self.assertRaises(claims.Refused) as caught:
            await self.signup(user="last", email="l@example.org", address="last")
        self.assertEqual(caught.exception.http_status, 503)
        # A flood of sign-ups does not stop "Add a dongle".
        ref, _ = await self.add()
        self.assertEqual(self.claims.status(ref)["state"], "waiting")

    async def test_malformed_requests(self):
        good = {"v": 2, "id": LOGIN, "secret": SECRET, "token": claims.new_token()[0]}
        for change in ({"v": 1}, {"v": True}, {"id": LOGIN.upper()}, {"secret": "ab"}, {"token": None},
                       {"token": "A" * 25}):
            self.assertEqual(self.enrol.handle(json.dumps({**good, **change}).encode()), (400, None), change)
        self.assertEqual(self.enrol.handle(b"[]"), (400, None))
        self.assertEqual(self.enrol.handle(b"x" * 513), (413, None))
        self.assertLessEqual(len(json.dumps(good)), enrol.MAX_REQUEST)
        self.assertEqual((self.claims.waiting, self.claims.finished, self.broker.calls), ({}, {}, []))

    async def test_disabled_account_claim_is_refused_in_either_order(self):
        for delete_first in (True, False):
            account = await self.fx.account(f"gone{int(delete_first)}")
            login = ("4" if delete_first else "5") * 32
            ref, token = await self.add(account)
            if delete_first:
                deletion = asyncio.create_task(self.devices.delete_account(account))
                await asyncio.sleep(0)
                self.request(token, login=login)
            else:
                self.request(token, login=login)
                deletion = asyncio.create_task(self.devices.delete_account(account))
            await deletion
            await self.claims.settle()
            self.assertNotIn(login, self.broker.clients)
            self.assertEqual(await self.rows(), [])
            self.assertEqual(self.claims.status(ref)["state"], "refused")


if __name__ == "__main__":
    unittest.main()
