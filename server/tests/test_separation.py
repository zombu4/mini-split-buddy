# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""One account reaches nothing of another: every route with a reference or an id, and the socket.

A route added later without a case here makes the test fail.
"""
import asyncio
import unittest

from tests.apphelper import ORIGIN, PASSWORD, AppCase
from msbweb import security


class Separation(AppCase):
    async def asyncSetUp(self):
        await super().asyncSetUp()
        self.a = await self.sign_in("alice")
        self.b = await self.sign_in("bob")
        self.login, self.ref = await self.dongle(self.b, "bob's room")
        await security.create_app_token(self.db, self.b.id, "bob's phone")
        self.token_id = (await self.db.fetchone("SELECT id FROM app_tokens"))["id"]
        response = await self.b.call("POST", "/api/v1/claims", {})
        self.claim = (await response.json())["ref"]
        self.mail_token = "0" * 64
        response = await self.b.call("POST", f"/api/v1/dongles/{self.ref}/automations",
                                     {"name": "tell me", "trigger": {"type": "filter"}, "notify": {"on": True}})
        self.rule = (await response.json())["id"]

    def cases(self):
        """(method, route pattern) -> (path, body). A path holds something of bob's."""
        r, c, t = self.ref, self.claim, self.token_id
        auto, rule = f"/api/v1/dongles/{r}/automations", f"/api/v1/dongles/{r}/automations/{self.rule}"
        settings = f"/api/v1/dongles/{r}/automation-settings"
        new = {"name": "x", "trigger": {"type": "filter"}, "notify": {"on": True}}
        return {
            ("GET", "/api/v1/dongles/{ref}/automations"): (auto, None),
            ("POST", "/api/v1/dongles/{ref}/automations"): (auto, new),
            ("POST", "/api/v1/dongles/{ref}/automations/pair"): (auto + "/pair", {"rules": [new, new]}),
            ("PUT", "/api/v1/dongles/{ref}/automations/order"): (auto + "/order", {"ids": [self.rule]}),
            ("POST", "/api/v1/dongles/{ref}/automations/copy"): (auto + "/copy", {"from": r}),
            ("PATCH", "/api/v1/dongles/{ref}/automations/{id}"): (rule, {"enabled": False}),
            ("DELETE", "/api/v1/dongles/{ref}/automations/{id}"): (rule, None),
            ("POST", "/api/v1/dongles/{ref}/automations/{id}/run"): (rule + "/run", None),
            ("DELETE", "/api/v1/dongles/{ref}/automation-pending/{field}"):
                (f"/api/v1/dongles/{r}/automation-pending/power", None),
            ("GET", "/api/v1/dongles/{ref}/automation-settings"): (settings, None),
            ("PATCH", "/api/v1/dongles/{ref}/automation-settings"): (settings, {"filter_hours": 20}),
            ("POST", "/api/v1/dongles/{ref}/filter-reset"): (f"/api/v1/dongles/{r}/filter-reset", None),
            ("GET", "/api/v1/claims/{ref}"): (f"/api/v1/claims/{c}", None),
            ("DELETE", "/api/v1/claims/{ref}"): (f"/api/v1/claims/{c}", None),
            ("POST", "/api/v1/claims/{ref}/session"): (f"/api/v1/claims/{c}/session", None),
            ("GET", "/api/v1/dongles/{ref}"): (f"/api/v1/dongles/{r}", None),
            ("PATCH", "/api/v1/dongles/{ref}"): (f"/api/v1/dongles/{r}", {"name": "mine now"}),
            ("DELETE", "/api/v1/dongles/{ref}"): (f"/api/v1/dongles/{r}", None),
            ("POST", "/api/v1/dongles/{ref}/unblock"): (f"/api/v1/dongles/{r}/unblock", None),
            ("POST", "/api/v1/dongles/{ref}/command"): (f"/api/v1/dongles/{r}/command", {"mode": "off"}),
            ("DELETE", "/api/v1/tokens/{id}"): (f"/api/v1/tokens/{t}", None),
            # Administrator's routes do not exist for an ordinary account.
            ("POST", "/api/v1/admin/accounts/{id}/disable"): (f"/api/v1/admin/accounts/{self.b.id}/disable", None),
            ("POST", "/api/v1/admin/accounts/{id}/enable"): (f"/api/v1/admin/accounts/{self.b.id}/enable", None),
            ("DELETE", "/api/v1/admin/accounts/{id}"): (f"/api/v1/admin/accounts/{self.b.id}", {"password": PASSWORD}),
            ("POST", "/api/v1/admin/blocked/{ref}/unblock"): (f"/api/v1/admin/blocked/{r}/unblock", None),
        }

    # Routes whose {…} is not something an account owns: a random value that is its own proof, or the setup check.
    NOT_OWNED = {("POST", "/api/v1/reset/{token}"), ("POST", "/api/v1/confirm/{token}"),
                 ("GET", "/setup-check/{random}")}

    def test_every_route_has_a_case(self):
        with_part = {(route.method, route.resource.canonical) for route in self.app.router.routes()
                     if "{" in route.resource.canonical}
        self.assertEqual(with_part - self.NOT_OWNED, set(self.cases()))

    async def check_nothing_reached(self):
        # The rounds together ask more than one sign-in may in a minute; the request limit is not what is looked at.
        self.services.api_limit._events.clear()
        for (method, pattern), (path, body) in self.cases().items():
            with self.subTest(method=method, route=pattern):
                response = await self.a.call(method, path, body)
                self.assertEqual(response.status, 404)
        listed = await (await self.a.call("GET", "/api/v1/dongles")).json()
        self.assertEqual(listed, {"dongles": []})
        tokens = await (await self.a.call("GET", "/api/v1/tokens")).json()
        self.assertEqual(tokens, {"tokens": []})
        async with self.client.ws_connect("/api/v1/ws", headers={**self.a.headers(), "Origin": ORIGIN}) as socket:
            await socket.send_json({"type": "watch", "dongle": self.ref})
            message = await asyncio.wait_for(socket.receive_json(), 5)
            self.assertEqual(message, {"type": "removed", "dongle": self.ref, "data": None})
            self.broker.deliver(f"msb/d/{self.login}/up/state", b'{"room":20}')
            await self.services.store.drain()
            with self.assertRaises(asyncio.TimeoutError):
                await socket.receive_json(timeout=0.3)

    async def test_before_and_after_every_change(self):
        await self.check_nothing_reached()
        self.assertEqual((await self.b.call("GET", f"/api/v1/dongles/{self.ref}")).status, 200)
        response = await self.b.call("PATCH", "/api/v1/account",
                                     {"password": PASSWORD, "new_password": "a different long one"})
        self.assertEqual(response.status, 200)
        await self.check_nothing_reached()
        await self.services.devices.disable_account(self.b.id)
        await self.check_nothing_reached()
        await self.services.devices.enable_account(self.b.id)
        await self.services.devices.remove(self.b.id, self.ref)
        await self.check_nothing_reached()
        await self.services.devices.delete_account(self.b.id)
        await self.check_nothing_reached()


if __name__ == "__main__":
    unittest.main()
