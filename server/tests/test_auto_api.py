# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The automation routes: sign-in, CSRF, checking, limits, order, copying and running now."""
import asyncio
import unittest

from tests.apphelper import ORIGIN
from tests.autohelper import AutoCase, caps

OFF = {"power": False}


class Routes(AutoCase):
    def changes(self, ref):
        base = f"/api/v1/dongles/{ref}"
        return [("POST", base + "/automations"), ("POST", base + "/automations/pair"),
                ("PUT", base + "/automations/order"),
                ("POST", base + "/automations/copy"), ("PATCH", base + "/automations/1"),
                ("DELETE", base + "/automations/1"), ("POST", base + "/automations/1/run"),
                ("DELETE", base + "/automation-pending/power"), ("PATCH", base + "/automation-settings"),
                ("POST", base + "/filter-reset"), ("PATCH", "/api/v1/automation-settings"),
                ("POST", "/api/v1/notices/seen"), ("POST", "/api/v1/push/subscriptions"),
                ("DELETE", "/api/v1/push/subscriptions"), ("POST", "/api/v1/push/test")]

    def reads(self, ref):
        base = f"/api/v1/dongles/{ref}"
        return [base + "/automations", base + "/automation-settings", "/api/v1/automation-settings",
                "/api/v1/notices", "/api/v1/push/key", "/api/v1/push/subscriptions"]

    async def test_every_route_wants_a_sign_in(self):
        unit = await self.unit()
        for method, path in [("GET", p) for p in self.reads(unit.ref)] + self.changes(unit.ref):
            with self.subTest(method=method, path=path):
                response = await self.client.request(method, path, json=None if method == "GET" else {},
                                                     headers={"Origin": ORIGIN})
                self.assertEqual(response.status, 401)

    async def test_every_change_wants_the_token_and_the_origin(self):
        unit = await self.unit()
        for method, path in self.changes(unit.ref):
            for drop, value in (("X-CSRF-Token", "wrong"), ("Origin", "https://evil.example.org")):
                with self.subTest(method=method, path=path, changed=drop):
                    response = await self.user.call(method, path, headers={drop: value})
                    self.assertEqual(response.status, 403)

    async def test_the_list(self):
        unit = await self.unit()
        number = await self.rule(unit, at="07:00", actions=OFF)
        document = await (await self.user.call("GET", f"/api/v1/dongles/{unit.ref}/automations")).json()
        self.assertEqual([r["id"] for r in document["automations"]], [number])
        self.assertEqual((document["timezone"], document["place"], document["offers"]["protocol"]),
                         ("America/New_York", True, "AUX"))

    async def test_twenty_rules_a_dongle(self):
        unit = await self.unit()
        for n in range(20):
            await self.rule(unit, at="07:00", actions=OFF)
        await self.rule(unit, at="07:00", actions=OFF, status=409)

    async def test_rules_sent_side_by_side_do_not_pass_the_limit(self):
        unit = await self.unit()
        for _ in range(19):
            await self.rule(unit, at="07:00", actions=OFF)
        body = {"name": "more", "trigger": {"type": "time", "at": "07:00", "days": [1]}, "actions": OFF}
        path = f"/api/v1/dongles/{unit.ref}/automations"
        answers = await asyncio.gather(*(self.user.call("POST", path, body) for _ in range(4)))
        self.assertEqual(sorted(a.status for a in answers), [200, 409, 409, 409])
        other = await self.unit()
        await self.rule(other, at="08:00", actions=OFF)
        await self.rule(other, at="09:00", actions=OFF)
        target = await self.unit()
        for _ in range(18):
            await self.rule(target, at="07:00", actions=OFF)
        path = f"/api/v1/dongles/{target.ref}/automations/copy"
        await asyncio.gather(*(self.user.call("POST", path, {"from": other.ref}) for _ in range(3)))
        listed = await (await self.user.call("GET", f"/api/v1/dongles/{target.ref}/automations")).json()
        self.assertEqual(len(listed["automations"]), 20)

    async def test_bad_bodies(self):
        unit = await self.unit()
        number = await self.rule(unit, at="07:00", actions=OFF)
        base = f"/api/v1/dongles/{unit.ref}"
        bad = [("PATCH", f"/automations/{number}", {}), ("PATCH", f"/automations/{number}", {"ref": "x"}),
               ("PUT", "/automations/order", {"ids": []}), ("PUT", "/automations/order", {"ids": [number, number]}),
               ("PATCH", "/automation-settings", {"timezone": "Nowhere/None"}),
               ("PATCH", "/automation-settings", {"latitude": 91, "longitude": 0}),
               ("PATCH", "/automation-settings", {"latitude": 1}),
               ("PATCH", "/automation-settings", {"filter_hours": 19}),
               ("PATCH", "/automation-settings", {"other": 1})]
        for method, path, body in bad:
            with self.subTest(path=path, body=body):
                self.assertEqual((await self.user.call(method, base + path, body)).status, 400)

    async def test_order_and_run_now(self):
        unit = await self.unit()
        first = await self.rule(unit, at="07:00", actions=OFF)
        second = await self.rule(unit, at="08:00", actions={"target": 20})
        base = f"/api/v1/dongles/{unit.ref}/automations"
        self.assertEqual((await self.user.call("PUT", base + "/order", {"ids": [second, first]})).status, 200)
        listed = await (await self.user.call("GET", base)).json()
        self.assertEqual([r["id"] for r in listed["automations"]], [second, first])
        response = await self.user.call("POST", f"{base}/{second}/run")
        self.assertEqual((await response.json())["result"], "sending")
        await self.step()
        self.assertEqual(unit.commands, [{"target": 20}])
        await unit.offline()
        response = await self.user.call("POST", f"{base}/{first}/run")
        self.assertEqual((await response.json())["result"], "waiting")
        path = f"/api/v1/dongles/{unit.ref}/automation-pending/power"
        self.assertEqual((await self.user.call("DELETE", path)).status, 200)
        self.assertEqual((await self.user.call("DELETE", path)).status, 404)

    async def test_copying_checks_each_rule(self):
        source = await self.unit()
        await self.rule(source, at="07:00", actions=OFF, name="off")
        await self.rule(source, at="08:00", actions={"self_clean": True}, name="clean")
        target = await self.unit(caps("TCL", clean_extra=False))
        response = await self.user.call("POST", f"/api/v1/dongles/{target.ref}/automations/copy",
                                        {"from": source.ref})
        document = await response.json()
        self.assertEqual((document["copied"], [s["name"] for s in document["skipped"]]), (1, ["clean"]))

    async def test_overlapping_room_rules_are_warned_of(self):
        unit = await self.unit()
        for name, op, value, mode in (("warm", "below", 24, "heat"), ("cold", "above", 22, "cool")):
            response = await self.user.call("POST", f"/api/v1/dongles/{unit.ref}/automations", {
                "name": name, "trigger": {"type": "room", "op": op, "value": value}, "actions": {"mode": mode}})
        self.assertEqual(len((await response.json())["warnings"]), 1)


if __name__ == "__main__":
    unittest.main()
