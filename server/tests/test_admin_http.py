# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The administrator's routes: hidden from everybody else, audited, and never a dongle's name or state."""
import time
import unittest

from tests.apphelper import ORIGIN, PASSWORD, AppCase
from msbweb import security

ADMIN = "/api/v1/admin/"


class Admin(AppCase):
    async def asyncSetUp(self):
        await super().asyncSetUp()
        self.admin = await self.sign_in("root", admin=True)
        self.user = await self.sign_in("alice")
        self.login, self.ref = await self.dongle(self.user, "secret room name")

    def routes(self):
        a = self.user.id
        return (("GET", "accounts"), ("GET", "blocked"), ("GET", "audit"), ("POST", f"accounts/{a}/disable"),
                ("POST", f"accounts/{a}/enable"), ("DELETE", f"accounts/{a}"),
                ("POST", f"blocked/{self.ref}/unblock"))

    async def test_not_found_for_everyone_else(self):
        response = await self.client.post("/api/v1/session", headers={"Origin": ORIGIN},
                                          json={"user": "root", "password": PASSWORD, "app": "phone"})
        bearer = {"Authorization": f"Bearer {(await response.json())['token']}"}
        for method, path in self.routes():
            with self.subTest(method=method, path=path):
                for headers in ({}, bearer):
                    answer = await self.client.request(method, ADMIN + path, headers=headers)
                    self.assertEqual((answer.status, await answer.text()), (404, "web"))
                answer = await self.user.call(method, ADMIN + path)
                self.assertEqual((answer.status, await answer.text()), (404, "web"))
        self.assertEqual(await self.db.fetch("SELECT id FROM audit"), [])
        self.assertEqual((await self.client.put(ADMIN + "accounts")).status, 404)

    async def test_changes_refused_without_csrf_or_origin(self):
        url = ADMIN + f"accounts/{self.user.id}/disable"
        for change in ({"X-CSRF-Token": "no"}, {"Origin": "https://other.example.org"}):
            self.assertEqual((await self.admin.call("POST", url, headers=change)).status, 403)

    async def test_one_audit_row_per_change(self):
        for method, path, body in (("POST", f"accounts/{self.user.id}/disable", None),
                                   ("POST", f"accounts/{self.user.id}/enable", None),
                                   ("DELETE", f"accounts/{self.user.id}", {"password": PASSWORD})):
            self.assertEqual((await self.admin.call(method, ADMIN + path, body)).status, 200, path)
        rows = await (await self.admin.call("GET", ADMIN + "audit")).json()
        self.assertEqual([(r["action"], r["target"], r["dongles"]) for r in rows],
                         [("delete", "alice", 1), ("enable", "alice", 1), ("disable", "alice", 1)])
        self.assertNotIn(self.login, self.broker.clients)
        # Audit rows are kept 365 days.
        await security.purge(self.db, now=time.time() + 364 * 86400)
        self.assertEqual(len(await self.db.fetch("SELECT id FROM audit")), 3)
        await security.purge(self.db, now=time.time() + 365 * 86400 + 1)
        self.assertEqual(await self.db.fetch("SELECT id FROM audit"), [])

    async def test_own_account_and_password(self):
        for method, path in (("POST", f"accounts/{self.admin.id}/disable"), ("DELETE", f"accounts/{self.admin.id}")):
            answer = await self.admin.call(method, ADMIN + path, {"password": PASSWORD})
            self.assertEqual((answer.status, await answer.json()), (409, {"error": "own_account"}))
        answer = await self.admin.call("DELETE", ADMIN + f"accounts/{self.user.id}", {"password": "wrong password"})
        self.assertEqual(answer.status, 403)
        answer = await self.admin.call("DELETE", "/api/v1/account", {"password": PASSWORD})
        self.assertEqual(answer.status, 409)

    async def test_blocked_list_and_unblock(self):
        await self.services.devices.block(self.login)
        blocked = await (await self.admin.call("GET", ADMIN + "blocked")).json()
        self.assertEqual([set(b) for b in blocked], [{"ref", "account", "until"}])
        accounts = await (await self.admin.call("GET", ADMIN + "accounts")).text()
        self.assertNotIn("secret room name", accounts)
        self.assertNotIn(self.login, accounts)
        self.assertEqual((await self.admin.call("POST", ADMIN + f"blocked/{self.ref}/unblock")).status, 200)
        self.assertTrue(self.broker.clients[self.login]["enabled"])
        self.assertEqual((await self.admin.call("POST", ADMIN + f"blocked/{self.ref}/unblock")).status, 404)


if __name__ == "__main__":
    unittest.main()
