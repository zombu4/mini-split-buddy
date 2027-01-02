# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The indoor fan during a rule's clean of an AUX unit: the watch and the journal. The put-back does not use it."""
import json
from unittest import mock

from tests.autohelper import AutoCase, caps, stamp
from msbweb import autorules, data, messages

LOG = "msbweb.automations"
BEFORE = {"power": True, "mode": "cool", "target": 24, "fan": "auto", "swing": "off", "turbo": False, "eco": False}


def fan_caps(protocol="AUX"):
    """As firmware 2.6.0-rc3 says it: a read-only number."""
    document = caps(protocol)
    document["extras"].append({"key": "indoor_fan", "writable": False, "type": "number", "name": "Indoor fan"})
    return document


class Watching(AutoCase):
    def watches(self, unit):
        return [json.loads(p) for t, p in self.broker.published if t == f"msb/d/{unit.login}/down/watch"]

    async def renew(self):
        await self.services.store.watch_once()

    async def running(self, fan=5, document=None):
        """A unit whose clean of a rule is in step running; returns (unit, rule id)."""
        unit = await self.fan_unit(document or fan_caps(), fan)
        number = await self.rule(unit, at="07:00", actions={"self_clean": True})
        await self.at(4, 7)
        await self.step(1)
        await unit.report()
        await self.step(21)
        await self.step(1)
        self.assertEqual((await self.row(unit))["step"], "running")
        return unit, number

    async def fan_unit(self, document, fan):
        unit = await self.unit(document, online=False)
        if fan is not None:
            unit.state["extras"] = {**unit.state["extras"], "indoor_fan": fan}
        await unit.online()
        return unit

    async def row(self, unit):
        return next((p for p in await data.pending(self.db, self.user.id, unit.ref)
                     if p["field"] == "self_clean"), None)

    async def finish(self, unit, **extras):
        await unit.report(extras={"clean": False, **extras})
        await self.step()

    async def entering(self):
        """The watch messages that the step to running itself sends."""
        unit = await self.fan_unit(fan_caps(), 5)
        await self.rule(unit, at="07:00", actions={"self_clean": True})
        await self.at(4, 7)
        await self.step(1)
        await unit.report()
        await self.step(21)
        before = len(self.watches(unit))
        await self.step(1)
        return unit, self.watches(unit)[before:]

    async def test_one_watch_at_entry_then_one_each_renewal_and_none_each_pass(self):
        unit, sent = await self.entering()
        self.assertEqual(sent, [{"watch": 60}])
        self.assertEqual(messages.WATCH_REPEAT, 30)
        count = len(self.watches(unit))
        for _ in range(5):
            await unit.report()
            await self.step(1)
        self.assertEqual(len(self.watches(unit)), count)
        await self.renew()
        await self.renew()
        self.assertEqual(len(self.watches(unit)), count + 2)

    async def test_a_page_and_the_clean_share_one_renewal(self):
        unit, _ = await self.running()
        reader = mock.AsyncMock()
        await self.services.hub.attach(reader, self.user.id)
        self.assertTrue(await self.services.hub.watch(reader, unit.ref))
        count = len(self.watches(unit))
        await self.renew()
        self.assertEqual(len(self.watches(unit)), count + 1)
        self.services.hub.detach(reader)                    # the page closes: the clean keeps the watch
        await self.renew()
        self.assertEqual(len(self.watches(unit)), count + 2)
        await self.finish(unit)
        count = len(self.watches(unit))
        await self.renew()
        self.assertEqual(len(self.watches(unit)), count)

    async def test_watched_again_after_the_dongle_reconnects(self):
        unit, _ = await self.running()
        await unit.offline()
        count = len(self.watches(unit))
        await unit.online()
        self.assertEqual(self.watches(unit)[count:], [{"watch": 60}])

    async def test_watched_and_logged_again_after_a_server_restart(self):
        unit, _ = await self.running()
        self.services.store._kept.clear()                   # memory of the former run
        count = len(self.watches(unit))
        self.engine = self.make_engine()
        await self.engine.refresh()
        self.assertEqual(self.watches(unit)[count:], [{"watch": 60}])
        with self.assertLogs(LOG, "INFO") as logged:
            await unit.report()
        self.assertIn(f"self clean of {unit.ref}: indoor_fan first: 5", "\n".join(logged.output))
        await self.renew()
        self.assertEqual(len(self.watches(unit)), count + 2)

    async def test_the_first_sample_each_change_absent_and_the_summary_are_logged(self):
        with self.assertLogs(LOG, "INFO") as logged:
            unit, _ = await self.running(fan=5)
            await unit.report(extras={"indoor_fan": 5})
            await unit.report(extras={"indoor_fan": 2})
            await unit.report(extras={"indoor_fan": 2})
            del unit.state["extras"]["indoor_fan"]
            await unit.report()
            await unit.report()
            await unit.report(extras={"indoor_fan": 0})
            self.clock.now += 40
            await self.finish(unit)
        lines = [line.split(f"{unit.ref}: ", 1)[1] for line in logged.output if "indoor_fan" in line]
        self.assertEqual(lines, [
            "indoor_fan first: 5", "indoor_fan 5 -> 2", "indoor_fan 2 -> absent", "indoor_fan absent -> 0",
            "indoor_fan summary (self clean done): first 5, last sample 0 (0 s ago), changes 3, disconnects 0, "
            "gaps 1, inconclusive"])

    async def test_a_disconnect_and_the_reconnect_are_logged(self):
        unit, _ = await self.running(fan=5)
        with self.assertLogs(LOG, "INFO") as logged:
            self.clock.now += 10
            await unit.offline()
            await unit.offline()
            await unit.online()
            await unit.report()
        lines = [line.split(f"{unit.ref}: ", 1)[1] for line in logged.output if "indoor_fan" in line]
        self.assertEqual(lines, ["indoor_fan disconnected, last sample 5 (11 s ago)", "indoor_fan reconnected: 5"])

    async def test_only_a_whole_number_0_to_7_over_a_valid_link_counts(self):
        unit, _ = await self.running(fan=5)
        for value in (True, False, 8, -1, 2.0, "3", None):
            with self.subTest(value=value):
                await unit.report(extras={"indoor_fan": 5})
                with self.assertLogs(LOG, "INFO") as logged:
                    await unit.report(extras={"indoor_fan": value})
                self.assertIn("indoor_fan 5 -> unknown", "\n".join(logged.output))
        await unit.report(extras={"indoor_fan": 5})
        with self.assertLogs(LOG, "INFO") as logged:
            await unit.report(link=False)
        self.assertIn("indoor_fan 5 -> unknown", "\n".join(logged.output))

    async def test_a_cancelled_clean_of_a_dongle_that_is_away_ends_the_watch(self):
        unit, _ = await self.running()
        await unit.offline()
        with self.assertLogs(LOG, "INFO") as logged:
            response = await self.user.call("DELETE", f"/api/v1/dongles/{unit.ref}/automation-pending/self_clean")
        self.assertEqual(response.status, 200, await response.text())
        self.assertIn("indoor_fan summary (the clean was removed)", "\n".join(logged.output))
        count = len(self.watches(unit))
        await self.renew()
        self.assertEqual(len(self.watches(unit)), count)

    async def test_no_observation_of_another_protocol(self):
        with self.assertLogs(LOG, "INFO") as logged:
            unit, _ = await self.running(document=fan_caps("Haier") | {"clean_command": True})
        self.assertNotIn("indoor_fan", "\n".join(logged.output))
        count = len(self.watches(unit))
        await self.renew()
        self.assertEqual(len(self.watches(unit)), count)

    async def test_a_dongle_without_the_field_cleans_and_is_put_back(self):
        with self.assertLogs(LOG, "INFO") as logged:
            unit, number = await self.running(fan=None, document=caps())
            await self.finish(unit)
        self.assertIn("indoor_fan first: absent", "\n".join(logged.output))
        self.assertEqual((await self.held(unit, number))["last_result"], "self clean done")
        self.assertEqual(unit.commands[-1], {"power": True, "mode": "cool"})

    async def test_the_fan_is_never_snapshotted_or_put_back(self):
        state = {"mode": "cool", "target": 24, "fan": "auto", "swing": "off",
                 "extras": {"turbo": False, "eco": False, "indoor_fan": 0}}
        self.assertEqual(autorules.snapshot(state, fan_caps()), BEFORE)
        unit, _ = await self.running(fan=5)
        self.assertEqual(json.loads((await self.row(unit))["before_state"]), BEFORE)
        await self.finish(unit, indoor_fan=0)
        self.assertNotIn("indoor_fan", await self.held(unit))
        self.assertEqual(unit.commands, [{"power": False}, {"clean": True}, {"power": True, "mode": "cool"}])

    async def test_a_stopped_fan_does_not_end_the_clean_or_put_anything_back(self):
        unit, _ = await self.running(fan=5)
        sent = list(unit.commands)
        for value in (0, 0, 0):
            await unit.report(extras={"indoor_fan": value})
            await self.step(120)
        self.assertEqual((await self.row(unit))["step"], "running")
        self.assertEqual(unit.commands, sent)
        self.assertLess(self.clock.now, stamp(4, 8))
