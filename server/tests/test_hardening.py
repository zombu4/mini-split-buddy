# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The limits and refusals added for server 1.0.0-rc5, over HTTP and with the claims."""
import asyncio
import json
import time
import unittest
from unittest import mock

from tests.apphelper import ORIGIN, PASSWORD, AppCase, User
from msbweb import app as appmod, claims, data, limits, security

ADMIN = "/api/v1/admin/"
SECRET, OTHER = "cd" * 32, "ef" * 32


class Case(AppCase):
    async def enrol(self, token, login, secret=SECRET):
        response = await self.client.post("/dongle/v1/enrol",
                                          data=json.dumps({"v": 2, "id": login, "secret": secret, "token": token}))
        return await response.json()

    async def line(self, user=None, **signup):
        """(reference, token) of a new link line: "Add a dongle" of a signed-in User, or the sign-up of a name."""
        if isinstance(user, User):
            response = await user.call("POST", "/api/v1/claims", {})
        else:
            response = await self.client.post("/api/v1/claims", headers={"Origin": ORIGIN},
                                              json={"user": user, "password": PASSWORD, **signup})
        document = await response.json()
        self.assertEqual(response.status, 200, document)
        return document["ref"], document["line"].rsplit(";", 1)[1]


class NoMove(Case):
    async def test_another_accounts_line_does_not_take_a_linked_dongle(self):
        alice, bob = await self.sign_in("alice"), await self.sign_in("bob")
        login, ref = await self.dongle(alice, "kitchen")
        claim, token = await self.line(bob)
        self.assertEqual(await self.enrol(token, login), {"state": "waiting"})
        await self.services.claims.settle()
        self.assertEqual(await self.enrol(token, login), {"state": "refused", "reason": "busy"})
        status = await (await bob.call("GET", f"/api/v1/claims/{claim}")).json()
        self.assertEqual(status, {"state": "refused", "text": claims.LINKED})
        self.assertNotIn("alice", status["text"])
        self.assertEqual(self.broker.clients[login]["password"], "x")
        self.assertIsNotNone(await data.dongle(self.db, alice.id, ref))
        self.assertEqual(await data.dongles(self.db, bob.id), [])

    async def test_a_sign_up_with_a_taken_dongle_makes_no_account(self):
        alice = await self.sign_in("alice")
        login, _ = await self.dongle(alice)
        claim, token = await self.line(user="mallory", email="m@example.org")
        await self.enrol(token, login)
        await self.services.claims.settle()
        self.assertEqual((await self.enrol(token, login))["reason"], "busy")
        self.assertEqual(self.services.claims.status(claim)["text"], claims.LINKED)
        self.assertIsNone(await self.db.fetchone("SELECT id FROM accounts WHERE username = 'mallory'"))
        self.assertEqual(await self.db.fetch("SELECT at FROM signup_log"), [])

    async def test_the_owner_gives_a_new_secret(self):
        alice = await self.sign_in("alice")
        login, _ = await self.dongle(alice)
        _, token = await self.line(alice)
        await self.enrol(token, login, OTHER)
        await self.services.claims.settle()
        self.assertEqual(await self.enrol(token, login, OTHER), {"state": "done", "account": "alice"})
        self.assertEqual(self.broker.clients[login]["password"], OTHER)


class Signup(Case):
    async def post(self, name="newbie"):
        return await self.client.post("/api/v1/claims", headers={"Origin": ORIGIN},
                                      json={"user": name, "email": f"{name}@example.org", "password": PASSWORD})

    async def make(self, number):
        self.services.signup_address._events.clear()
        name = f"person{number}"
        _, token = await self.line(user=name, email=f"{name}@example.org")
        await self.enrol(token, f"{number:032x}")
        await self.services.claims.settle()
        self.assertEqual((await self.enrol(token, f"{number:032x}"))["state"], "done")

    async def test_closed_costs_no_hash_and_tells_no_names(self):
        await self.fx.account("taken")
        await data.set_signup(self.db, False)
        with mock.patch.object(security, "hash_password_async", side_effect=AssertionError("hashed")):
            for name in ("taken", "free"):
                response = await self.post(name)
                self.assertEqual((response.status, (await response.json())["error"]), (403, claims.CLOSED))
        session = await (await self.client.get("/api/v1/session")).json()
        self.assertFalse(session["signup_open"])

    async def test_switching_off_ends_what_is_waiting(self):
        _, token = await self.line(user="late", email="late@example.org")
        await data.set_signup(self.db, False)
        await self.enrol(token, "12" * 16)
        await self.services.claims.settle()
        self.assertEqual((await self.enrol(token, "12" * 16))["state"], "refused")
        self.assertIsNone(await self.db.fetchone("SELECT id FROM accounts WHERE username = 'late'"))

    async def test_three_new_accounts_a_day_from_one_address(self):
        await self.make(1)
        await self.make(2)
        await self.make(3)
        self.services.signup_address._events.clear()
        response = await self.post("fourth")
        self.assertEqual((response.status, (await response.json())["error"]), (429, claims.DAILY))
        # A restart of the web app does not lift it: the count is in the database.
        fresh = claims.Claims(self.db, self.services.devices, self.mailer, self.services.accounts)
        with self.assertRaises(claims.Refused):
            await fresh.add_signup("fifth", "f@example.org", "hash", "unknown", "unknown")
        await fresh.add_signup("fifth", "f@example.org", "hash", "192.0.2.9", "192.0.2.0/24")
        await security.purge(self.db, now=time.time() + 86401)
        await fresh.add_signup("sixth", "s@example.org", "hash", "unknown", "unknown")

    async def test_the_server_wide_cap(self):
        with mock.patch.dict(limits.LIMITS, {"signup_daily_server": ("max", 1)}):
            await self.make(1)
            response = await self.post("other")
            self.assertEqual((response.status, (await response.json())["error"]), (429, claims.DAILY_SERVER))

    async def test_a_failed_binding_gives_the_place_back(self):
        _, token = await self.line(user="unlucky", email="u@example.org")
        self.broker.failing = True
        await self.enrol(token, "34" * 16)
        await self.services.claims.settle()
        self.assertEqual(await self.db.fetch("SELECT at FROM signup_log"), [])
        self.assertIsNone(await self.db.fetchone("SELECT id FROM accounts WHERE username = 'unlucky'"))

    async def test_the_administrators_switch(self):
        admin, user = await self.sign_in("root", admin=True), await self.sign_in("alice")
        response = await user.call("PUT", ADMIN + "signup", {"open": False})
        self.assertEqual((response.status, await response.text()), (404, "web"))
        response = await admin.call("PUT", ADMIN + "signup", {"open": False}, headers={"X-CSRF-Token": "no"})
        self.assertEqual(response.status, 403)
        self.assertEqual((await admin.call("PUT", ADMIN + "signup", {"open": "yes"})).status, 400)
        self.assertTrue(await data.signup_open(self.db))
        for on in (False, True):
            self.assertEqual((await admin.call("PUT", ADMIN + "signup", {"open": on})).status, 200)
            self.assertEqual(await data.signup_open(self.db), on)
        rows = await (await admin.call("GET", ADMIN + "audit")).json()
        self.assertEqual([r["action"] for r in rows], ["signup_on", "signup_off"])


class SignInLimit(Case):
    async def attempt(self, password):
        response = await self.client.post("/api/v1/session", headers={"Origin": ORIGIN},
                                          json={"user": "alice", "password": password})
        self.client.session.cookie_jar.clear()
        return response.status

    async def test_requests_in_flight_together_do_not_overrun(self):
        await self.fx.account("alice", PASSWORD)
        reached, release = [], asyncio.Event()

        async def slow(stored, password):
            reached.append(password)
            await release.wait()
            return False

        with mock.patch.object(security, "verify_password_async", slow):
            tasks = [asyncio.create_task(self.attempt("wrong password %d" % n)) for n in range(20)]
            await asyncio.sleep(0.5)
            release.set()
            statuses = await asyncio.gather(*tasks)
        self.assertEqual(len(reached), 5)
        self.assertEqual(sorted(set(statuses)), [401, 429])

    async def test_good_sign_ins_are_not_counted(self):
        await self.fx.account("alice", PASSWORD)
        statuses = [await self.attempt(PASSWORD) for _ in range(12)]
        self.assertEqual(set(statuses), {200})


class ResetToken(Case):
    async def test_the_eleventh_try_is_refused(self):
        for expected in [404] * 10 + [429]:
            response = await self.client.post("/api/v1/reset/" + "a" * 64, headers={"Origin": ORIGIN},
                                              json={"password": PASSWORD})
            self.assertEqual(response.status, expected)

    async def test_an_unknown_token_costs_no_hash(self):
        with mock.patch.object(security, "hash_password_async", side_effect=AssertionError("hashed")):
            self.assertIsNone(await self.services.accounts.apply_reset(self.db, "b" * 64, PASSWORD))


class PresentPassword(Case):
    async def change(self, user, password):
        return (await user.call("PATCH", "/api/v1/account", {"password": password, "new_password": "n" * 12})).status

    async def second(self, user):
        """Another signed-in browser of the same account."""
        cookie, csrf = await security.create_session(self.db, user.id)
        return User(user.client, user.name, user.id, cookie, csrf)

    async def test_the_fifth_wrong_try_ends_that_session_alone(self):
        thief = await self.sign_in("alice")
        owner = await self.second(thief)
        for expected in (403, 403, 403, 403, 401):
            self.assertEqual(await self.change(thief, "wrong password"), expected)
        self.assertEqual((await thief.call("GET", "/api/v1/account")).status, 401)
        self.assertEqual((await owner.call("GET", "/api/v1/account")).status, 200)
        self.assertEqual(await self.change(owner, PASSWORD), 200)

    async def test_a_good_one_clears_the_count(self):
        user = await self.sign_in("alice")
        for turn in range(2):
            for _ in range(4):
                self.assertEqual(await self.change(user, "wrong password"), 403)
            response = await user.call("PATCH", "/api/v1/account",
                                       {"password": PASSWORD, "email": f"a{turn}@example.org"})
            self.assertEqual(response.status, 200)

    async def test_the_account_wide_cap_ends_nothing(self):
        user = await self.sign_in("alice")
        for _ in range(20):
            self.services.password_account.add(user.id, time.monotonic())
        self.assertEqual(await self.change(user, PASSWORD), 429)
        self.assertEqual((await user.call("GET", "/api/v1/account")).status, 200)

    async def test_address_changes_are_counted(self):
        user = await self.sign_in("alice")
        for number, expected in enumerate((200,) * 5 + (429,)):
            response = await user.call("PATCH", "/api/v1/account",
                                       {"password": PASSWORD, "email": f"a{number}@example.org"})
            self.assertEqual(response.status, expected)


class OpenSockets(Case):
    async def open(self, user):
        socket = await self.client.ws_connect("/api/v1/ws", headers={**user.headers(), "Origin": ORIGIN})
        await asyncio.sleep(0.05)
        return socket

    async def used(self):
        return [r["last_used"] for r in await self.db.fetch("SELECT last_used FROM sessions")]

    async def test_a_live_session_stays_and_is_not_marked_used(self):
        user = await self.sign_in("alice")
        await self.open(user)
        await self.db.execute("UPDATE sessions SET last_used = last_used - 100")
        before = await self.used()
        await self.services.hub.recheck()
        self.assertEqual((len(self.services.hub._sockets), await self.used()), (1, before))

    async def test_what_ran_out_is_closed(self):
        for what in ("UPDATE sessions SET last_used = last_used - %d" % security.SESSION_IDLE,
                     "UPDATE sessions SET created = created - %d" % security.SESSION_LIFE,
                     "UPDATE accounts SET disabled = TRUE", "DELETE FROM sessions"):
            with self.subTest(what=what):
                await self.db.execute("DELETE FROM accounts")
                socket = await self.open(await self.sign_in("alice"))
                await self.db.execute(what)
                await self.services.hub.recheck()
                self.assertEqual(self.services.hub._sockets, {})
                self.assertIn((await socket.receive(timeout=5)).type.name, ("CLOSE", "CLOSING", "CLOSED"))


class RunningRecheck(Case):
    """The recheck as the running app does it, on its own."""

    async def asyncSetUp(self):
        faster = mock.patch.object(appmod, "RECHECK_EVERY", 0.05)
        faster.start()
        self.addCleanup(faster.stop)
        await super().asyncSetUp()

    async def open_socket(self, headers):
        socket = await self.client.ws_connect("/api/v1/ws", headers=headers)
        await asyncio.sleep(0.2)
        return socket

    async def all_closed(self):
        deadline = time.monotonic() + 5
        while self.services.hub._sockets and time.monotonic() < deadline:
            await asyncio.sleep(0.05)
        return not self.services.hub._sockets

    async def test_session_and_token_sockets_are_closed_by_the_app_itself(self):
        user = await self.sign_in("alice")
        token = await security.create_app_token(self.db, user.id, "phone")
        by_session = await self.open_socket({**user.headers(), "Origin": ORIGIN})
        by_token = await self.open_socket({"Authorization": "Bearer " + token})
        self.assertEqual(sorted(s.kind for s in self.services.hub._sockets.values()), ["session", "token"])
        await self.db.execute("DELETE FROM sessions")
        await self.db.execute("DELETE FROM app_tokens")
        self.assertTrue(await self.all_closed())
        self.assertIn((await by_session.receive(timeout=5)).type.name, ("CLOSE", "CLOSING", "CLOSED"))
        self.assertIn((await by_token.receive(timeout=5)).type.name, ("CLOSE", "CLOSING", "CLOSED"))

    async def test_an_unexpected_error_does_not_end_the_task(self):
        real, failed = self.services.hub.recheck, []

        async def recheck():
            if not failed:
                failed.append(True)
                raise ValueError("boom")
            await real()

        with mock.patch.object(self.services.hub, "recheck", recheck), \
                self.assertLogs("msbweb", "ERROR") as logged:
            await self.open_socket({**(await self.sign_in("alice")).headers(), "Origin": ORIGIN})
            await self.db.execute("DELETE FROM sessions")
            self.assertTrue(await self.all_closed())
        self.assertIn("open sockets not checked", logged.output[0])


if __name__ == "__main__":
    unittest.main()
