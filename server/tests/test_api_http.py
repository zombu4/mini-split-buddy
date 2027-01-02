# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The HTTP rules of design 9.5 and 9.6."""
import asyncio
import json
import pathlib
import time
import unittest
from unittest import mock

from aiohttp import web

from tests.apphelper import ORIGIN, PASSWORD, AppCase
from msbweb import api, data, limits, notices, security, totp


class Api(AppCase):
    async def test_start_up_removes_abandoned_sign_ups(self):
        old, young = await self.fx.account("abandoned"), await self.fx.account("young")
        await self.db.execute("UPDATE accounts SET signup_pending = TRUE")
        await self.db.execute("UPDATE accounts SET created = created - 1800 WHERE id = %s", (old,))
        await self.services.startup()
        self.assertEqual([r["id"] for r in await self.db.fetch("SELECT id FROM accounts")], [young])

    async def test_session_shapes(self):
        anonymous = await (await self.client.get("/api/v1/session")).json()
        self.assertEqual(anonymous, {"user": None, "reset_available": False, "signup_open": True})
        stale = await (await self.client.get("/api/v1/session", headers={"Cookie": "__Host-msb=abc"})).json()
        self.assertIsNone(stale["user"])
        user = await self.sign_in("alice")
        document = await (await user.call("GET", "/api/v1/session")).json()
        self.assertEqual((document["user"], document["csrf"]), ("alice", user.csrf))
        self.assertNotIn("admin", document)
        admin = await self.sign_in("root", admin=True)
        notices.raise_(self.settings.notices, "cert", "ends soon")
        document = await (await admin.call("GET", "/api/v1/session")).json()
        self.assertTrue(document["admin"])
        self.assertEqual([n["id"] for n in document["notices"]], ["cert"])

    async def test_temperature_unit_of_the_account(self):
        user = await self.sign_in("alice")
        url = "/api/v1/preferences"

        async def units():
            session = await (await user.call("GET", "/api/v1/session")).json()
            account = await (await user.call("GET", "/api/v1/account")).json()
            return session["unit"], account["unit"]

        self.assertEqual(await units(), ("F", "F"))
        response = await user.call("PATCH", url, {"unit": "C"})   # no password needed
        self.assertEqual((response.status, await response.json()), (200, {"ok": True}))
        self.assertEqual(await units(), ("C", "C"))
        for body in ({"unit": "X"}, {"unit": "f"}, {"unit": 1}, {"unit": ["C"]}, {}):
            self.assertEqual((await user.call("PATCH", url, body)).status, 400, body)
        anonymous = await self.client.patch(url, json={"unit": "F"}, headers={"Origin": ORIGIN})
        self.assertEqual(anonymous.status, 401)
        headers = {k: v for k, v in user.headers(True).items() if k != "X-CSRF-Token"}
        self.assertEqual((await self.client.patch(url, json={"unit": "F"}, headers=headers)).status, 403)
        self.assertEqual(await units(), ("C", "C"))
        self.assertNotIn("unit", await (await self.client.get("/api/v1/session")).json())

    async def test_cookie_flags_and_email_sign_in(self):
        await self.fx.account("Bob")
        response = await self.client.post("/api/v1/session", headers={"Origin": ORIGIN},
                                          json={"user": "BOB@Example.org", "password": PASSWORD})
        self.assertEqual(response.status, 200)
        header = response.headers["Set-Cookie"]
        for flag in ("Secure", "HttpOnly", "SameSite=Strict"):
            self.assertIn(flag, header)

    async def test_changes_need_type_origin_and_csrf(self):
        user = await self.sign_in("alice")
        url = "/api/v1/session"
        headers = user.headers(True)
        no_type = {k: v for k, v in headers.items() if k != "Content-Type"}
        self.assertEqual((await self.client.delete(url, headers=no_type)).status, 415)
        for change in ({"Origin": "https://other.example.org"}, {"X-CSRF-Token": "0" * 64}):
            response = await self.client.delete(url, data=b"{}", headers={**headers, **change})
            self.assertEqual(response.status, 403, change)
        self.assertEqual((await self.client.post(url, json={"user": "alice", "password": PASSWORD})).status, 403)
        self.assertEqual((await user.call("DELETE", url)).status, 200)

    async def test_sign_in_again_with_an_older_cookie_needs_no_token(self):
        # A sign-in page from before (back button, second tab) sends the old cookie and no token: it must work.
        user = await self.sign_in("alice")
        headers = {k: v for k, v in user.headers(True).items() if k != "X-CSRF-Token"}
        response = await self.client.post("/api/v1/session", headers=headers,
                                          data=json.dumps({"user": "alice", "password": PASSWORD}))
        self.assertEqual(response.status, 200)
        # Every other change still needs the token.
        self.assertEqual((await self.client.delete("/api/v1/session", data=b"{}", headers=headers)).status, 403)

    async def test_bearer_needs_neither_and_ignores_cookies(self):
        user = await self.sign_in("alice")
        response = await self.client.post("/api/v1/session", headers={"Origin": ORIGIN},
                                          json={"user": "alice", "password": PASSWORD, "app": "phone"})
        token = (await response.json())["token"]
        bearer = {"Authorization": f"Bearer {token}"}
        document = await (await self.client.get("/api/v1/session", headers=bearer)).json()
        self.assertEqual(document["user"], "alice")
        self.assertNotIn("csrf", document)
        self.assertEqual((await self.client.delete("/api/v1/session", json={}, headers=bearer)).status, 200)
        both = {**user.headers(), "Authorization": "Bearer wrong"}
        self.assertEqual((await self.client.get("/api/v1/dongles", headers=both)).status, 401)

    async def test_too_large_body(self):
        response = await self.client.post("/api/v1/session", headers={"Origin": ORIGIN},
                                          json={"user": "a" * 17000, "password": "x"})
        self.assertEqual(response.status, 413)

    async def test_reset_unavailable(self):
        response = await self.client.post("/api/v1/reset", json={"email": "a@example.org"},
                                          headers={"Origin": ORIGIN})
        self.assertEqual((response.status, await response.json()), (503, {"error": "reset_unavailable"}))

    async def test_unknown_things_answer_the_reply_text(self):
        for method, path, status in (("GET", "/nothing", 404), ("GET", "/api/v1/nothing", 404),
                                     ("PUT", "/api/v1/session", 405), ("GET", "/dongle/v1/enrol", 405),
                                     ("POST", "/dongle/v1/enrol", 400)):
            with self.subTest(path=path, method=method):
                response = await self.client.request(method, path, data=b"x")
                self.assertEqual(response.status, status)
                self.assertEqual(await response.text(), "web")
                self.assertEqual(response.content_type, "text/plain")

    async def test_every_reply_is_uncached_and_nameless(self):
        for path in ("/", "/app.css", "/api/v1/session", "/nothing"):
            response = await self.client.get(path)
            self.assertEqual(response.headers["Cache-Control"], "no-store", path)
            self.assertNotIn("Server", response.headers, path)
            self.assertIn("default-src 'self'", response.headers["Content-Security-Policy"])

    async def test_pages_are_served(self):
        for name in ("index.html", "signup.html", "signin.html", "reset.html", "dongles.html", "dongle.html",
                     "account.html", "api.js", "temp.js", "icons.svg", "tokens.css"):
            self.assertEqual((await self.client.get("/" + name)).status, 200, name)

    async def test_address_only_from_the_header_and_refusals_kept_7_days(self):
        headers = {"Origin": ORIGIN, "X-MSB-Client": "192.0.2.7", "X-Forwarded-For": "198.51.100.1"}
        await self.client.post("/api/v1/session", json={"user": "nobody", "password": "x" * 12}, headers=headers)
        rows = await self.db.fetch("SELECT address FROM refused_signins")
        self.assertEqual(rows, [{"address": "192.0.2.7"}])
        await security.purge(self.db, now=time.time() + 7 * 86400 + 1)
        self.assertEqual(await self.db.fetch("SELECT address FROM refused_signins"), [])

    async def test_sign_in_limit_per_account_and_address(self):
        await self.fx.account("alice")

        async def attempt(password, client):
            response = await self.client.post("/api/v1/session", json={"user": "alice", "password": password},
                                              headers={"Origin": ORIGIN, "X-MSB-Client": client})
            return response.status

        for _ in range(5):
            self.assertEqual(await attempt("wrong password!", "192.0.2.1"), 401)
        self.assertEqual(await attempt(PASSWORD, "192.0.2.1"), 429)
        self.assertEqual(await attempt(PASSWORD, "198.51.100.2"), 200)   # another network

    async def attempt(self, password=PASSWORD, client="192.0.2.1", cookie=None, user="alice", **more):
        """One sign-in from an address, with a device cookie or none; the cookies it sets are not kept."""
        headers = {"Origin": ORIGIN, "X-MSB-Client": client}
        if cookie:
            headers["Cookie"] = f"{api.DEVICE_COOKIE}={cookie}"
        response = await self.client.post("/api/v1/session", headers=headers,
                                          json={"user": user, "password": password, **more})
        self.client.session.cookie_jar.clear()
        return response

    async def fill(self, user="alice"):
        """Five wrong passwords from one network: from now on a further try there waits, and so does an unknown
        device whose network has had its three. The delay is set long, so that slow hashing cannot outlast it."""
        self.services.slowdown.DELAYS = (60,) * 6
        for number in range(1, 6):
            response = await self.attempt("wrong password!", f"203.0.113.{number}", user=user)
            self.assertEqual(response.status, 401, number)

    async def test_the_account_slows_down_and_new_networks_do_not(self):
        await self.fx.account("alice")
        for user in ("alice", "nobody"):   # an unknown name is answered alike
            await self.fill(user)
            response = await self.attempt(client="203.0.113.6", user=user)   # the correct password, too early
            wait = int(response.headers["Retry-After"])
            self.assertEqual((response.status, await response.json()),
                             (429, {"error": f"wait {wait} seconds and try again"}))
            self.assertTrue(0 < wait <= 60, wait)
        self.assertEqual((await self.attempt(client="198.51.100.9")).status, 200)
        # A refused early try is neither kept nor counted against the address.
        self.assertEqual(len(await self.db.fetch("SELECT at FROM refused_signins")), 10)
        self.assertFalse(self.services.signin_address.held("203.0.113.6", time.monotonic()))

    async def test_a_known_device_does_not_wait(self):
        await self.fx.account("alice")
        response = await self.attempt(client="192.0.2.50")
        header = [h for h in response.headers.getall("Set-Cookie") if h.startswith(api.DEVICE_COOKIE)][0]
        for flag in ("Secure", "HttpOnly", "SameSite=Strict", "Path=/", "Max-Age=31536000"):
            self.assertIn(flag, header)
        cookie = response.cookies[api.DEVICE_COOKIE].value
        await self.fill()
        self.assertEqual((await self.attempt(client="203.0.113.7")).status, 429)
        forged = cookie.split(".")[0] + "." + "0" * 64
        self.assertEqual((await self.attempt(client="203.0.113.9", cookie=forged)).status, 429)
        # The cookie, from the waiting network; and, with the delay running again, the address that has signed in.
        self.assertEqual((await self.attempt(client="203.0.113.8", cookie=cookie)).status, 200)
        await self.fill()
        self.assertEqual((await self.attempt(client="203.0.113.7")).status, 429)
        self.assertEqual((await self.attempt(client="192.0.2.50")).status, 200)

    async def test_a_cookie_with_ten_wrong_passwords_is_unknown(self):
        await self.fx.account("alice")
        cookie = (await self.attempt(client="192.0.2.50")).cookies[api.DEVICE_COOKIE].value
        await self.fill()
        for number in range(10):
            response = await self.attempt("wrong password!", f"203.0.113.{20 + number}", cookie=cookie)
            self.assertEqual(response.status, 401, number)
        self.assertEqual((await self.attempt(client="203.0.113.40", cookie=cookie)).status, 429)

    async def test_a_password_change_makes_a_new_device_cookie(self):
        user = await self.sign_in("alice")
        old = (await self.attempt(client="192.0.2.50")).cookies[api.DEVICE_COOKIE].value
        response = await user.call("PATCH", "/api/v1/account", {"password": PASSWORD, "new_password": "n" * 14},
                                   headers={"X-MSB-Client": "192.0.2.60"})
        new = response.cookies[api.DEVICE_COOKIE].value
        self.client.session.cookie_jar.clear()
        self.services.known_address = limits.Recent(30 * 86400, 10)
        await self.fill()
        self.assertEqual((await self.attempt("n" * 14, "203.0.113.7", cookie=old)).status, 429)
        self.assertEqual((await self.attempt("n" * 14, "203.0.113.7", cookie=new)).status, 200)

    async def reset(self, account, client, password):
        """The password is reset by mail from an address (the token itself is test_mail.py's matter)."""
        async def applied(db, token, new):
            await data.set_password_hash(db, account, security.hash_password(new))
            return account

        with mock.patch.object(self.services.accounts, "apply_reset", applied):
            response = await self.client.post("/api/v1/reset/" + "0" * 64, json={"password": password},
                                              headers={"Origin": ORIGIN, "X-MSB-Client": client})
        self.client.session.cookie_jar.clear()
        self.assertEqual(response.status, 200)
        return response.cookies[api.DEVICE_COOKIE].value

    async def test_a_password_reset_ends_the_delay(self):
        account = await self.fx.account("alice")
        await self.fill()
        # The owner's new browser: its network's three tries mistyped, and now it waits.
        for _ in range(3):
            self.assertEqual((await self.attempt("mistyped password", "198.51.100.5")).status, 401)
        self.assertEqual((await self.attempt(client="198.51.100.5")).status, 429)
        cookie = await self.reset(account, "198.51.100.5", "n" * 14)
        self.assertEqual((await self.attempt("n" * 14, "198.51.100.5")).status, 200)
        # The browser is known by its cookie too, from anywhere; and the delay is over for the account.
        self.assertEqual((await self.attempt("n" * 14, "203.0.113.6", cookie=cookie)).status, 200)
        self.assertEqual((await self.attempt("n" * 14, "203.0.113.1")).status, 200)

    async def test_a_new_password_forgets_the_known_addresses(self):
        user = await self.sign_in("alice")
        account = (await self.db.fetchone("SELECT id FROM accounts"))["id"]
        for change in ("changed", "reset"):
            password = PASSWORD if change == "changed" else "n" * 14
            self.assertEqual((await self.attempt(password, "192.0.2.50")).status, 200)
            self.assertTrue(self.services.known_address.has((account, "192.0.2.50"), time.monotonic()), change)
            if change == "changed":
                response = await user.call("PATCH", "/api/v1/account", {"password": PASSWORD, "new_password": "n" * 14},
                                           headers={"X-MSB-Client": "192.0.2.60"})
                self.assertEqual(response.status, 200)
                self.client.session.cookie_jar.clear()
            else:
                await self.reset(account, "192.0.2.60", "m" * 14)
            self.assertFalse(self.services.known_address.has((account, "192.0.2.50"), time.monotonic()), change)
            self.assertTrue(self.services.known_address.has((account, "192.0.2.60"), time.monotonic()), change)

    async def test_a_known_device_ends_the_delay(self):
        await self.fx.account("alice")
        self.assertEqual((await self.attempt(client="192.0.2.50")).status, 200)
        await self.fill()
        # A stranger that gets in on a free try leaves the delay; the known device ends it.
        self.assertEqual((await self.attempt(client="198.51.100.9")).status, 200)
        self.assertEqual((await self.attempt(client="203.0.113.6")).status, 429)
        self.assertEqual((await self.attempt(client="192.0.2.50")).status, 200)
        self.assertEqual((await self.attempt(client="203.0.113.6")).status, 200)

    async def test_one_browser_keeps_a_device_entry_for_each_account(self):
        await self.fx.account("alice")
        await self.fx.account("bob")
        first = (await self.attempt()).cookies[api.DEVICE_COOKIE].value
        both = (await self.attempt(user="bob", cookie=first)).cookies[api.DEVICE_COOKIE].value
        again = (await self.attempt(cookie=both)).cookies[api.DEVICE_COOKIE].value
        self.assertEqual((len(both.split("~")), len(again.split("~"))), (2, 2))

    async def test_an_unused_recovery_code_does_not_wait(self):
        account = await self.fx.account("alice")
        code = "ABCD-EFGH-IJKL-MNOP"
        self.assertTrue(totp.is_recovery_code(code))
        await self.db.execute("INSERT INTO recovery_codes (account_id, code_hash) VALUES (%s, %s)",
                              (account, totp.recovery_hash(code)))
        await self.fill()
        self.assertEqual((await self.attempt(client="203.0.113.7", code="ABCD-EFGH-IJKL-MNOQ")).status, 429)
        self.assertEqual((await self.attempt(client="203.0.113.7", code=code)).status, 200)

    async def test_fifty_wrong_at_once_from_one_network_reach_the_hash_five_times(self):
        await self.fx.account("alice")
        reached, release = [], asyncio.Event()

        async def slow(stored, password):
            reached.append(password)
            await release.wait()
            return False

        with mock.patch.object(security, "verify_password_async", slow):
            tasks = [asyncio.create_task(self.attempt("wrong password!", f"203.0.113.{n}")) for n in range(1, 51)]
            await asyncio.sleep(0.5)
            release.set()
            statuses = [response.status for response in await asyncio.gather(*tasks)]
        self.assertEqual((len(reached), statuses.count(401), statuses.count(429)), (5, 5, 45))

    async def test_health_says_little_to_strangers(self):
        admin, user = await self.sign_in("root", admin=True), await self.sign_in("alice")
        through = {"X-MSB-Client": "192.0.2.7"}
        self.broker.connected.clear()
        anonymous = await self.client.get("/api/v1/health", headers=through)
        self.assertEqual((anonymous.status, await anonymous.json()), (200, {"ok": True}))
        self.assertEqual((await user.call("GET", "/api/v1/health", headers=through)).status, 200)
        self.assertEqual((await admin.call("GET", "/api/v1/health", headers=through)).status, 503)
        self.assertEqual((await self.client.get("/api/v1/health")).status, 503)   # the installer, over the socket
        with mock.patch.object(self.db, "fetch", side_effect=AssertionError("asked")), \
                mock.patch.object(self.db, "fetchone", side_effect=AssertionError("asked")):
            self.assertEqual((await self.client.get("/api/v1/health", headers=through)).status, 200)

    async def enrol(self, line, login="ab" * 16, secret="cd" * 32):
        """What a dongle does with a pasted line: ask, let the binding run, ask again."""
        request = {"v": 2, "id": login, "secret": secret, "token": line.split(";")[6]}
        first = await (await self.client.post("/dongle/v1/enrol", data=json.dumps(request))).json()
        await self.services.claims.settle()
        return first, await (await self.client.post("/dongle/v1/enrol", data=json.dumps(request))).json()

    async def test_sign_up_and_enrolment(self):
        response = await self.client.post(
            "/api/v1/claims", headers={"Origin": ORIGIN},
            json={"user": "newbie", "email": "N@Example.org", "password": PASSWORD})
        document = await response.json()
        ref, line = document["ref"], document["line"]
        parts = line.split(";")
        self.assertEqual((len(parts), parts[0], parts[1:5]),
                         (7, "msb2", self.settings.connection_line.split(";")[1:5]))
        session_url = f"/api/v1/claims/{ref}/session"
        self.assertEqual((await self.client.post(session_url, json={}, headers={"Origin": ORIGIN})).status, 404)
        first, second = await self.enrol(line)
        self.assertEqual((first, second), ({"state": "waiting"}, {"state": "done", "account": "newbie"}))
        status = await (await self.client.get(f"/api/v1/claims/{ref}")).json()
        self.assertEqual(status, {"state": "done", "text": None})
        row = await self.db.fetchone("SELECT email FROM accounts WHERE username = 'newbie'")
        self.assertEqual(row["email"], "n@example.org")
        # The page is signed in, once, and only from the site's own pages.
        self.assertEqual((await self.client.post(session_url, json={})).status, 403)
        response = await self.client.post(session_url, json={}, headers={"Origin": ORIGIN})
        self.assertEqual((response.status, (await response.json())["user"]), (200, "newbie"))
        self.assertIn(api.COOKIE, response.cookies)
        self.client.session.cookie_jar.clear()
        self.assertEqual((await self.client.post(session_url, json={}, headers={"Origin": ORIGIN})).status, 404)

    async def signup(self, user="newbie", email="n@example.org"):
        return await self.client.post("/api/v1/claims", headers={"Origin": ORIGIN},
                                      json={"user": user, "email": email, "password": PASSWORD})

    async def test_start_again(self):
        first = await (await self.signup()).json()
        self.assertEqual((await self.signup(user="other")).status, 429)
        second = await (await self.signup()).json()
        url = f"/api/v1/claims/{second['ref']}"
        self.assertEqual((await self.client.delete(url, json={})).status, 403)
        response = await self.client.delete(f"/api/v1/claims/{first['ref']}", json={}, headers={"Origin": ORIGIN})
        self.assertEqual(response.status, 404)
        self.assertEqual((await self.client.delete(url, json={}, headers={"Origin": ORIGIN})).status, 200)
        self.assertEqual((await (await self.client.get(url)).json())["state"], "refused")
        self.assertEqual((await self.signup(user="other")).status, 200)

    async def test_no_sign_up_session_after_a_password_reset(self):
        document = await (await self.signup()).json()
        await self.enrol(document["line"])
        row = await self.db.fetchone("SELECT id FROM accounts WHERE username = 'newbie'")
        with mock.patch.object(self.services.accounts, "apply_reset", mock.AsyncMock(return_value=row["id"])):
            response = await self.client.post("/api/v1/reset/" + "0" * 64, json={"password": PASSWORD},
                                              headers={"Origin": ORIGIN})
        self.assertEqual(response.status, 200)
        response = await self.client.post(f"/api/v1/claims/{document['ref']}/session", json={},
                                          headers={"Origin": ORIGIN})
        self.assertEqual(response.status, 404)
        self.assertNotIn(api.COOKIE, response.cookies)

    async def test_add_a_dongle(self):
        user = await self.sign_in("alice")
        document = await (await user.call("POST", "/api/v1/claims", {})).json()
        self.assertEqual((await self.enrol(document["line"]))[1], {"state": "done", "account": "alice"})
        status = await (await user.call("GET", f"/api/v1/claims/{document['ref']}")).json()
        self.assertEqual((status["state"], status["name"]), ("done", ""))
        await self.db.execute("UPDATE devices SET name = 'Hall unit' WHERE ref = %s", (status["dongle"],))
        status = await (await user.call("GET", f"/api/v1/claims/{document['ref']}")).json()
        self.assertEqual(status["name"], "Hall unit")
        self.assertEqual((await self.client.post("/api/v1/claims", json={}, headers={"Origin": ORIGIN})).status, 401)

    async def test_waiting_lines_end_with_password_and_sign_out(self):
        async def line(user):
            return await (await user.call("POST", "/api/v1/claims", {})).json()

        async def refused(document):
            answer = (await self.enrol(document["line"]))[0]
            self.assertEqual(answer, {"state": "refused", "reason": "expired"})

        user = await self.sign_in("alice")
        waiting = await line(user)
        response = await user.call("PATCH", "/api/v1/account",
                                   {"password": PASSWORD, "new_password": "a different long one"})
        self.assertEqual(response.status, 200)
        await refused(waiting)
        other = await self.sign_in("bob")
        waiting = await line(other)
        self.assertEqual((await other.call("DELETE", "/api/v1/session")).status, 200)
        await refused(waiting)
        third = await self.sign_in("carol")
        waiting = await line(third)
        with mock.patch.object(self.services.accounts, "apply_reset", mock.AsyncMock(return_value=third.id)):
            response = await self.client.post("/api/v1/reset/" + "0" * 64, json={"password": PASSWORD},
                                              headers={"Origin": ORIGIN})
        self.assertEqual(response.status, 200)
        await refused(waiting)
        self.assertEqual(await self.db.fetch("SELECT id FROM devices"), [])

    async def test_setup_check(self):
        value = "a1" * 16
        response = await self.client.get(f"/setup-check/{value}")
        self.assertEqual(response.status, 200)
        self.assertEqual(pathlib.Path(self.settings.setup_check).read_text(), value + "\n")
        self.assertEqual((await self.client.get("/setup-check/short")).status, 404)

    async def test_command_answers(self):
        user = await self.sign_in("alice")
        login, ref = await self.dongle(user)
        response = await user.call("POST", f"/api/v1/dongles/{ref}/command", {"mode": "cool"})
        self.assertEqual((response.status, await response.json()), (409, {"error": "offline"}))
        self.broker.deliver(f"msb/d/{login}/up/online", b"1")
        await self.services.store.drain()
        self.services.commands.timeout = 0.2
        response = await user.call("POST", f"/api/v1/dongles/{ref}/command", {"mode": "cool"})
        self.assertEqual(response.status, 504)

    async def test_socket_pings_every_30_seconds(self):
        user = await self.sign_in("alice")
        with mock.patch.object(api.web, "WebSocketResponse", wraps=web.WebSocketResponse) as made:
            async with self.client.ws_connect("/api/v1/ws", headers={**user.headers(), "Origin": ORIGIN}):
                pass
        self.assertEqual(made.call_args.kwargs["heartbeat"], 30)

    async def test_socket_needs_origin_with_a_cookie(self):
        user = await self.sign_in("alice")
        _, ref = await self.dongle(user)
        response = await self.client.get("/api/v1/ws", headers=user.headers())
        self.assertEqual(response.status, 403)
        async with self.client.ws_connect("/api/v1/ws", headers={**user.headers(), "Origin": ORIGIN}) as socket:
            await socket.send_json({"type": "watch", "dongle": ref})
            message = await asyncio.wait_for(socket.receive_json(), 5)
            self.assertEqual((message["type"], message["dongle"]), ("online", ref))


if __name__ == "__main__":
    unittest.main()
