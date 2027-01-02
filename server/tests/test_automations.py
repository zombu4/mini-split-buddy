# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The automations engine: firing, catching up, sending, confirming, the clean sequence, limits and run hours."""
import asyncio
import json
import unittest

from unittest import mock

from tests.autohelper import AutoCase, caps, every_clean_holds, stamp, switch
from msbweb import data, limits

ON = {"power": True, "mode": "cool"}
OFF = {"power": False}


class Firing(AutoCase):
    async def test_a_rule_fires_once_at_its_time(self):
        unit = await self.unit(mode="off")
        number = await self.rule(unit, at="07:00", actions={"power": True, "mode": "cool", "target": 22})
        await self.at(4, 6, 59)
        self.assertEqual(unit.commands, [])
        await self.at(4, 7)
        self.assertEqual(unit.commands, [{"power": True, "mode": "cool", "target": 22}])
        await self.step(1)
        self.assertEqual(await self.held(unit), {})
        self.assertEqual((await self.held(unit, number))["last_result"], "done")
        await self.step(60)
        self.assertEqual(len(unit.commands), 1)
        self.assertEqual((await self.held(unit, number))["next_due"], stamp(5, 7))

    async def test_a_missed_on_is_sent_when_the_dongle_is_back(self):
        unit = await self.unit(mode="off")
        await self.rule(unit, at="07:00", actions=ON)
        await unit.offline()
        await self.at(4, 7)
        self.assertEqual(await self.held(unit), ON)
        self.clock.now = stamp(4, 18)
        await unit.online()
        await self.step()
        self.assertEqual(unit.commands, [ON])

    async def test_of_a_missed_on_and_off_only_the_off_is_sent(self):
        unit = await self.unit()
        await self.rule(unit, at="08:00", actions=ON)
        await self.rule(unit, at="18:00", actions=OFF)
        await unit.offline()
        await self.at(4, 8)
        await self.at(4, 18)
        self.clock.now = stamp(4, 19)
        await unit.online()                       # somebody used the remote meanwhile: nothing is dropped for that
        await self.step()
        self.assertEqual(unit.commands, [OFF])

    async def test_missed_firings_go_in_the_order_they_were_due(self):
        unit = await self.unit()
        await self.rule(unit, at="08:00", actions={"target": 20})
        await self.rule(unit, at="07:00", actions={"target": 26})
        await unit.offline()
        await self.step(12 * 3600)                # the server was away: one pass sees both
        self.assertEqual(await self.held(unit), {"target": 20})

    async def test_a_value_waits_while_the_unit_is_off_and_goes_with_the_next_on(self):
        unit = await self.unit(mode="off")
        await self.rule(unit, at="07:00", actions={"target": 20, "fan": "low", "turbo": True})
        await self.rule(unit, at="08:00", actions=ON)
        await self.at(4, 7)
        self.assertEqual(unit.commands, [])
        await self.at(4, 8)
        self.assertEqual(unit.commands, [{"power": True, "mode": "cool", "target": 20, "fan": "low", "turbo": True}])

    async def test_an_off_leaves_the_other_settings_waiting(self):
        unit = await self.unit()
        await self.rule(unit, at="07:00", actions={"power": False})
        await self.rule(unit, at="07:00", actions={"target": 20})
        await self.at(4, 7)
        await self.step(1)
        self.assertEqual(unit.commands, [OFF])
        self.assertEqual(await self.held(unit), {"target": 20})

    async def test_off_wins_over_on_of_the_same_moment(self):
        unit = await self.unit()
        await self.rule(unit, at="07:00", actions=ON)
        await self.rule(unit, at="07:00", actions=OFF)
        await self.at(4, 7)
        self.assertEqual(unit.commands, [OFF])

    async def test_a_value_the_unit_has_is_not_sent(self):
        unit = await self.unit()
        number = await self.rule(unit, at="07:00", actions=ON)
        await self.at(4, 7)
        self.assertEqual(unit.commands, [])
        self.assertEqual((await self.held(unit, number))["last_result"], "the unit was set so already")

    async def test_days(self):
        unit = await self.unit()
        number = await self.rule(unit, at="07:00", days=[0], actions=OFF)
        self.assertEqual((await self.held(unit, number))["next_due"], stamp(10, 7))

    async def test_a_clock_set_back_does_not_fire_twice(self):
        unit = await self.unit()
        await self.rule(unit, at="07:00", actions={"target": 20})
        await self.at(4, 7)
        await self.at(4, 6)
        await unit.report(target=24)
        await self.at(4, 7, 1)
        self.assertEqual(unit.commands, [{"target": 20}])

    async def test_a_zone_moved_west_computes_again(self):
        unit = await self.unit()
        number = await self.rule(unit, at="07:00", actions=OFF)
        await self.patch_account(timezone="America/Los_Angeles")
        self.assertEqual((await self.held(unit, number))["next_due"], stamp(4, 10))

    async def test_a_zone_moved_east_counts_the_skipped_times_as_downtime(self):
        unit = await self.unit()
        await self.rule(unit, at="07:00", actions=OFF)
        await self.patch_account(timezone="Europe/London")     # 06:00 in New York is 11:00 there
        await self.step()
        self.assertEqual(unit.commands, [OFF])

    async def test_clock_rules_need_a_zone_and_sun_rules_a_place(self):
        unit = await self.unit()
        await self.patch_account(latitude=None, longitude=None)
        sun = {"type": "sun", "event": "set", "offset_min": 0, "days": list(range(7))}
        await self.rule(unit, trigger=sun, actions=OFF, status=409)
        await self.patch_account(timezone=None)
        await self.rule(unit, at="07:00", actions=OFF, status=409)

    async def test_a_person_s_command_takes_the_place_of_a_waiting_value(self):
        unit = await self.unit(mode="off")
        await self.rule(unit, at="07:00", actions={"target": 20, "fan": "low"})
        await self.at(4, 7)
        response = await self.user.call("POST", f"/api/v1/dongles/{unit.ref}/command", {"target": 25})
        self.assertEqual(response.status, 200)
        self.assertEqual(await self.held(unit), {"fan": "low"})

    async def test_changing_or_removing_a_rule_drops_its_waiting_settings(self):
        unit = await self.unit(online=False)
        first = await self.rule_offline(unit, "07:00", OFF)
        second = await self.rule_offline(unit, "07:00", {"fan": "low"})
        await self.at(4, 7)
        path = f"/api/v1/dongles/{unit.ref}/automations"
        self.assertEqual((await self.user.call("PATCH", f"{path}/{first}", {"enabled": False})).status, 200)
        self.assertEqual(await self.held(unit), {"fan": "low"})
        self.assertEqual((await self.user.call("DELETE", f"{path}/{second}")).status, 200)
        self.assertEqual(await self.held(unit), {})

    async def rule_offline(self, unit, at, actions):
        """A rule of a unit that said once what it can do and is away again."""
        await unit.online()
        number = await self.rule(unit, at=at, actions=actions)
        await unit.offline()
        return number


class Sending(AutoCase):
    async def fired(self, actions, **state):
        unit = await self.unit(**state)
        number = await self.rule(unit, at="07:00", actions=actions)
        return unit, number

    async def test_a_refusal_for_now_backs_off_and_keeps_the_setting(self):
        for status in (409, 404, 429, 503, 504):
            with self.subTest(status=status):
                self.clock.now = stamp(4, 6)
                unit, _ = await self.fired({"target": 20})
                unit.replies = [(status, {"error": "no"})] * 2
                await self.at(4, 7)
                self.assertEqual(len(unit.commands), 1)
                await unit.report()
                await self.step(31)
                self.assertEqual(len(unit.commands), 2)
                await unit.report()
                await self.step(31)
                self.assertEqual(len(unit.commands), 2)      # the second wait is 60 s
                self.assertEqual(await self.held(unit), {"target": 20})
                await unit.report()
                await self.step(31)
                self.assertEqual(len(unit.commands), 3)

    async def test_only_what_the_dongle_refuses_is_dropped(self):
        unit, number = await self.fired({"target": 20, "turbo": True})
        unit.replies = [(400, {"error": "bad"}), (200, {}), (400, {"error": "no turbo now"})]
        await self.at(4, 7)
        await self.step(1)
        self.assertEqual(unit.commands, [{"target": 20, "turbo": True}, {"target": 20}, {"turbo": True}])
        self.assertEqual(await self.held(unit), {})
        self.assertIn("refused: no turbo now", [n[1].split(": ", 1)[1] for n in self.notices.sent][0])

    async def test_what_was_applied_is_not_sent_again(self):
        unit, _ = await self.fired({"mode": "heat", "turbo": True})
        unit.replies = [(409, {"error": "busy", "applied": "state"})]
        await self.at(4, 7)
        await unit.report(mode="heat", cmd_seq=11)
        await self.step(31)
        self.assertEqual(unit.commands[-1], {"turbo": True})

    async def test_an_unconfirmed_command_is_sent_three_more_times(self):
        unit, number = await self.fired({"target": 20})
        unit.applies = False
        await self.at(4, 7)
        for _ in range(8):
            await self.step(160)
            await unit.report()
            await self.step()
        self.assertEqual(unit.commands, [{"target": 20}] * 4)
        self.assertEqual(await self.held(unit), {})
        self.assertEqual((await self.held(unit, number))["last_result"], "not confirmed by the unit")
        self.assertEqual(len(self.notices.sent), 1)

    async def test_time_away_uses_up_no_resend(self):
        unit, _ = await self.fired({"target": 20})
        unit.applies = False
        await self.at(4, 7)
        await unit.offline()
        await self.step(3600)
        await unit.online()
        await self.step()
        self.assertEqual(len(unit.commands), 1)

    async def test_a_newer_value_survives_the_confirmation_of_an_older_one(self):
        unit = await self.unit()
        await self.rule(unit, at="07:00", actions={"target": 20})
        await self.rule(unit, at="07:01", actions={"target": 26})
        unit.applies = False
        await self.at(4, 7)
        self.clock.now = stamp(4, 7, 1)
        await unit.report(cmd_seq=11, target=20)
        unit.applies = True
        await self.step()
        self.assertEqual(unit.commands, [{"target": 20}, {"target": 26}])

    async def test_a_restart_between_firing_and_sending(self):
        unit, _ = await self.fired(OFF)
        await unit.offline()
        await self.at(4, 7)
        self.engine = self.make_engine()
        await self.engine.refresh()
        await unit.online()
        await self.step()
        self.assertEqual(unit.commands, [OFF])

    async def test_power_changes_are_spaced(self):
        unit = await self.unit(mode="off")
        await self.rule(unit, at="07:00", actions=ON)
        await self.rule(unit, at="07:01", actions=OFF)
        await self.at(4, 7)
        await self.at(4, 7, 1)
        self.assertEqual(unit.commands, [ON])
        await self.at(4, 7, 5)
        self.assertEqual(unit.commands, [ON, OFF])

    async def test_the_hourly_limit_pauses_and_keeps_the_settings(self):
        unit, _ = await self.fired({"target": 20})
        for _ in range(limits.number("automation_commands_dongle")):
            self.engine.hour.add(unit.ref, stamp(4, 7))
        await self.at(4, 7)
        self.assertEqual((unit.commands, await self.held(unit)), ([], {"target": 20}))
        self.assertIn("paused for an hour", self.notices.sent[0][1])
        await self.step(3601)
        await unit.report()
        await self.step()
        self.assertEqual(unit.commands, [{"target": 20}])

    async def test_a_stop_that_meets_a_wake_ends_the_task(self):
        """The stop arrives in the turn of the loop in which the wake did: the task must still end."""
        engine = self.make_engine()
        loop = asyncio.get_running_loop()

        async def sleep_time():
            engine.wake.set()
            loop.call_soon(loop.call_soon, task.cancel)
            return 60

        engine._sleep_time = sleep_time
        task = asyncio.create_task(engine.run())
        await asyncio.wait([task], timeout=5)
        ended = task.done()
        if not ended:
            task.cancel()
            await asyncio.wait([task], timeout=5)
        self.assertTrue(ended, "the cancel was lost")

    async def test_the_task_runs_due_rules_by_itself(self):
        unit, _ = await self.fired(OFF)
        self.clock.now = stamp(4, 7)
        await unit.report()
        engine = self.engine
        del engine.run                                  # the real one again
        task = asyncio.create_task(engine.run())
        try:
            async with asyncio.timeout(10):
                while not unit.commands:
                    await asyncio.sleep(0.02)
        finally:
            task.cancel()
            await asyncio.gather(task, return_exceptions=True)
        self.assertEqual(unit.commands, [OFF])


class Conditions(AutoCase):
    ROOM = {"type": "room", "op": "below", "value": 19, "days": list(range(7))}

    async def room(self, unit, degrees, seconds=0):
        self.clock.now += seconds
        await unit.report(room=degrees)
        await self.step()

    async def test_room_temperature_crossing_and_arming(self):
        unit = await self.unit(mode="off", room=17.0)
        number = await self.rule(unit, trigger=self.ROOM, actions={"mode": "heat"})
        await self.room(unit, 17.0)
        await self.room(unit, 17.0, 60)
        self.assertEqual(unit.commands, [])             # new: not armed before the room was on the other side
        await self.room(unit, 20.0, 10)
        await self.room(unit, 18.0, 10)
        await self.room(unit, 18.0, 30)
        self.assertEqual(unit.commands, [])             # 45 s apart
        await self.room(unit, 18.0, 20)
        self.assertEqual(unit.commands, [{"mode": "heat"}])
        fired = (await self.held(unit, number))["last_fired"]
        await self.room(unit, 19.5, 10)                 # not yet 1.0 back
        await self.room(unit, 18.0, 10)
        await self.room(unit, 18.0, 60)
        self.assertEqual((await self.held(unit, number))["last_fired"], fired)
        await self.room(unit, 20.0, 10)
        await self.room(unit, 18.0, 10)
        await self.room(unit, 18.0, 60)
        self.assertEqual((await self.held(unit, number))["last_fired"], fired)      # at most once in 15 minutes
        self.engine = self.make_engine()                                            # also across a restart
        await self.engine.refresh()
        await unit.online()
        await self.room(unit, 18.0, 900)
        await self.room(unit, 18.0, 60)
        self.assertGreater((await self.held(unit, number))["last_fired"], fired)

    async def test_two_samples_of_one_connection(self):
        unit = await self.unit(mode="off", room=21.0)
        number = await self.rule(unit, trigger=self.ROOM, actions={"mode": "heat"})
        await self.room(unit, 21.0)
        await self.room(unit, 18.0, 10)
        await unit.offline()
        self.clock.now += 60
        await unit.online()                             # the first sample of the new connection
        await self.step()
        self.assertIsNone((await self.held(unit, number))["last_fired"])

    async def test_only_if_is_judged_when_the_setting_is_sent_where_unknown(self):
        unit = await self.unit()
        number = await self.rule(unit, at="07:00", actions={"mode": "heat"}, only_if={"power": "off"})
        await unit.offline()
        await self.at(4, 7)
        self.assertEqual(await self.held(unit), {"mode": "heat"})
        await unit.online()                             # the unit is on
        await self.step()
        self.assertEqual((unit.commands, await self.held(unit)), ([], {}))
        self.assertEqual((await self.held(unit, number))["last_result"], "skipped: the unit is not off")

    async def test_the_time_window(self):
        unit = await self.unit()
        number = await self.rule(unit, at="07:00", actions=OFF, only_if={"from": "22:00", "to": "06:00"})
        await self.at(4, 7)
        self.assertEqual(unit.commands, [])
        self.assertEqual((await self.held(unit, number))["last_result"], "skipped: outside its time window")

    async def test_a_notice_says_when_the_dongle_is_not_connected(self):
        unit = await self.unit()
        await self.rule(unit, at="07:00", actions=OFF, notify={"on": True, "text": "night", "channels": ["web"]})
        await unit.offline()
        await self.at(4, 7)
        self.assertEqual(self.notices.sent,
                         [(unit.ref, "night: the dongle is not connected, the setting will follow", ["web"])])


class Cleaning(AutoCase):
    async def sequence(self, document, start, running, restart=False, put_back=None):
        """put_back: the command that puts the unit back at once, of a unit that does not wait after a clean."""
        unit = await self.unit(document)
        number = await self.rule(unit, at="07:00", actions={"self_clean": True})
        await self.at(4, 7)
        self.assertEqual(unit.commands, [OFF])
        if restart:
            self.engine = self.make_engine()
            await self.engine.refresh()
            await unit.online()
        await self.step(1)                              # off is seen
        await self.step(10)
        self.assertEqual(unit.commands, [OFF])          # 20 s between off and the start
        await unit.report()
        await self.step(11)
        self.assertEqual(unit.commands, [OFF, start])
        await self.step(1)
        await self.step(300)                            # a clean outlasts the pause between two power changes
        await unit.report(extras={running: False})
        await self.step()
        # Where nothing waits after the clean, what the unit shows already is gone and the rest is on its way.
        self.assertEqual(await self.held(unit), put_back or {"power": True, "mode": "cool", "target": 24,
                                                             "fan": "auto", "swing": "off", "turbo": False,
                                                             "eco": False})
        self.assertEqual((await self.held(unit, number))["last_result"], "self clean done")
        self.assertEqual(unit.commands, [OFF, start, *([put_back] if put_back else [])])
        return unit

    async def test_aux(self):
        await self.sequence(caps(), {"clean": True}, "clean", put_back={"power": True, "mode": "cool"})

    async def test_haier(self):
        await self.sequence(caps("Haier", clean_extra=False, clean_command=True), {"clean_start": True},
                            "self_clean")

    async def test_restart_in_the_middle(self):
        await self.sequence(caps(), {"clean": True}, "clean", restart=True,
                            put_back={"power": True, "mode": "cool"})

    async def test_midea_takes_the_start_as_it_is(self):
        unit = await self.unit(caps("Midea", clean_extra=False, clean_command=True))
        await self.rule(unit, at="07:00", actions={"self_clean": True})
        await self.at(4, 7)
        self.assertEqual(unit.commands, [{"clean_start": True}])

    async def test_no_clean_reported(self):
        unit = await self.unit(caps("Midea", clean_extra=False, clean_command=True))
        number = await self.rule(unit, at="07:00", actions={"self_clean": True})
        unit.cleans = False
        await self.at(4, 7)
        self.clock.now += 601
        await unit.report()
        await self.step()
        self.assertEqual((await self.held(unit, number))["last_result"], "clean not reported")
        self.assertEqual((len(unit.commands), len(self.notices.sent)), (1, 1))

    async def test_everything_waits_during_a_clean_and_ten_minutes_after(self):
        unit = await self.unit(caps("Haier", clean_extra=False, clean_command=True))
        await self.rule(unit, at="07:00", actions={"target": 20})
        await unit.report(mode="off", extras={"clean": True})
        await self.at(4, 7)
        await unit.report(mode="cool", extras={"clean": False})
        await self.step(1)
        self.assertEqual(unit.commands, [])
        await self.step(599)
        await unit.report()
        await self.step(2)
        self.assertEqual(unit.commands, [{"target": 20}])

    async def test_clean_events_fire_rules(self):
        unit = await self.unit()
        await self.rule(unit, trigger={"type": "clean", "event": "finished"}, notify={"on": True, "text": "clean"})
        await unit.report(mode="off", extras={"clean": True})
        await self.step()
        self.assertEqual(self.notices.sent, [])
        await unit.report(extras={"clean": False})
        await self.step()
        self.assertEqual([n[1] for n in self.notices.sent], ["clean"])

    async def test_older_firmware_is_named(self):
        unit = await self.unit(caps("Midea", clean_extra=False))
        response = await self.user.call("POST", f"/api/v1/dongles/{unit.ref}/automations",
                                        {"name": "c", "trigger": {"type": "filter"}, "actions": {"self_clean": True}})
        self.assertEqual(response.status, 409)
        self.assertEqual((await response.json())["error"], "needs dongle firmware 2.6.0")


# The state documents as the dongle builds them (apiClimateJson in src/api_core.cpp; extrasJson of
# src/proto/proto_midea.cpp, proto_aux.cpp and proto_haier.cpp, cut to the keys that differ per protocol).
def midea_extras(clean):
    extras = {"eco": False, "turbo": False, "sleep": False, "freeze_protection": False, "fahrenheit": True,
              "beeper": False}
    if clean is not None:
        extras["self_clean"] = clean
    return extras


def aux_extras(clean):
    return {"turbo": False, "mute": False, "sleep": False, "health": False, "clean": clean, "display": True,
            "mildew": False, "fahrenheit": True}


def haier_extras(clean):
    return {"sleep": False, "self_clean": clean, "sterilize_clean": False, "beeper": False, "fahrenheit": True}


KINDS = {"Midea": (caps("Midea", clean_extra=False, clean_command=True), midea_extras),
         "AUX": (caps(), aux_extras),
         "Haier": (caps("Haier", clean_extra=False, clean_command=True), haier_extras)}


# kinds used for the clean limit only: TCL, and a protocol the server does not name
OTHER_KINDS = {"TCL": (caps("TCL", clean_extra=False, clean_command=True), haier_extras),
               "Gree": (caps("Gree", clean_extra=False, clean_command=True), haier_extras)}

# protocol: the seconds a clean may take (owner, 2027-01-01: "Per unit type")
LIMITS = {"Midea": 2700, "AUX": 4500, "Haier": 4500, "TCL": 4500, "Gree": 4500}


class CleanReports(AutoCase):
    async def report(self, unit, kind, mode, clean, link=True):
        unit.state = {"protocol": kind, "link": link, "valid": True, "mode": mode, "target": 24.0, "fan": "auto",
                      "swing": "off", "room": 21.0, "outdoor": 5.0, "error": 0, "cmd_seq": unit.state["cmd_seq"],
                      "extras": {**KINDS, **OTHER_KINDS}[kind][1](clean)}
        unit.send("state", unit.state)
        await self.services.store.drain()

    async def started(self, kind, **rule):
        """A clean started with "run now": returns (unit, rule id)."""
        unit = await self.unit({**KINDS, **OTHER_KINDS}[kind][0], online=False)
        await unit.online()
        await self.report(unit, kind, "cool", False)
        number = await self.rule(unit, at="05:00", actions={"self_clean": True}, **rule)
        unit.applies = False                          # the reports below are the dongle's
        response = await self.user.call("POST", f"/api/v1/dongles/{unit.ref}/automations/{number}/run")
        self.assertEqual(response.status, 200, await response.text())
        await self.step()
        if kind != "Midea":                           # off first, then the start 20 s later
            await self.report(unit, kind, "off", False)
            await self.step()
            await self.step(21)
        return unit, number

    async def row(self, unit):
        rows = await data.pending(self.db, self.user.id, unit.ref)
        return rows[0] if rows else None

    async def result(self, unit, number):
        return (await self.held(unit, number))["last_result"]

    async def test_the_start_is_recorded_and_each_stage_is_named(self):
        for kind in KINDS:
            with self.subTest(kind=kind):
                unit, number = await self.started(kind)
                row = await self.row(unit)
                self.assertEqual((row["step"], row["sent_at"]), ("start", self.clock.now))
                self.assertGreaterEqual(row["sends"], 1)
                self.assertEqual(await self.result(unit, number), "sent")
                await self.report(unit, kind, "off", True)
                await self.step(2)
                self.assertEqual((await self.row(unit))["step"], "running")
                self.assertEqual(await self.result(unit, number), "self clean running")
                for _ in range(33):
                    await self.report(unit, kind, "off", True)
                    await self.step(60)
                await self.report(unit, kind, "off", False)
                await self.step(1)
                self.assertNotIn("self_clean", await self.held(unit))
                self.assertEqual(await self.result(unit, number), "self clean done")

    async def test_a_lost_unit_link_does_not_end_a_clean(self):
        unit, number = await self.started("Midea")
        await self.rule(unit, trigger={"type": "clean", "event": "finished"}, notify={"on": True, "text": "finished"})
        await self.services.automations.refresh()
        await self.report(unit, "Midea", "off", True)
        await self.step(2)
        # The link drops: the module forgets the property but keeps the climate state valid. Back again, the status
        # comes before the property has been read.
        await self.report(unit, "Midea", "off", None, link=False)
        await self.step(2)
        await self.report(unit, "Midea", "off", None)
        await self.step(2)
        self.assertEqual((await self.row(unit))["step"], "running")
        self.assertEqual(self.notices.sent, [])
        await self.report(unit, "Midea", "off", True)
        await self.step(2)
        await self.report(unit, "Midea", "off", False)
        await self.step(1)
        self.assertEqual(await self.result(unit, number), "self clean done")
        self.assertEqual([n[1] for n in self.notices.sent], ["finished"])

    async def test_an_end_that_is_never_reported_stops_holding_at_the_limit(self):
        unit, number = await self.started("Midea")
        await self.report(unit, "Midea", "off", True)
        await self.step(2)
        for _ in range(46):
            await self.report(unit, "Midea", "off", None)
            await self.step(60)
        self.assertIsNone(await self.row(unit))
        self.assertEqual(await self.result(unit, number), "the end of the self clean was not seen")

    async def test_a_clean_still_reported_is_given_up_at_the_limit_of_its_protocol(self):
        for kind, limit in LIMITS.items():
            with self.subTest(kind=kind):
                self.notices.sent.clear()
                unit, number = await self.started(kind)
                await self.report(unit, kind, "off", True)
                await self.step(2)
                since = (await self.row(unit))["step_at"]
                self.clock.now = since + limit - 1
                await self.report(unit, kind, "off", True)
                await self.step()
                self.assertEqual((await self.row(unit))["step"], "running")
                self.assertEqual(self.notices.sent, [])
                self.clock.now = since + limit
                await self.report(unit, kind, "off", True)
                await self.step()
                self.assertIsNone(await self.row(unit))
                why = f"self clean still reported after {limit // 60} minutes"
                self.assertEqual(await self.result(unit, number), why)
                self.assertEqual([n[1] for n in self.notices.sent if n[0] == unit.ref],
                                 [f"Self clean: {why}. The unit was not put back as it was."])

    async def silent(self, unit):
        """A state of a linked unit that says nothing about a clean: no clean key at all."""
        unit.state = {**unit.state, "link": True, "extras": {"turbo": False}}
        unit.send("state", unit.state)
        await self.services.store.drain()

    async def test_a_clean_of_its_own_holds_to_the_limit_of_its_protocol(self):
        for kind, limit in LIMITS.items():
            with self.subTest(kind=kind):
                self.clock.now = stamp(4, 6, 30)
                unit = await self.unit({**KINDS, **OTHER_KINDS}[kind][0], online=False)
                await unit.online()
                await self.report(unit, kind, "off", True)          # started with the remote
                seen = self.clock.now                               # then only states without a clean key
                await self.rule(unit, at="07:00", actions={"fan": "low", "power": True})
                await self.silent(unit)
                self.clock.now = stamp(4, 7)
                await self.silent(unit)
                await self.step()
                self.assertGreater(seen + limit - 1, self.clock.now)
                self.clock.now = seen + limit - 1
                await self.silent(unit)
                await self.step()
                self.assertEqual(unit.commands, [])
                self.clock.now = seen + limit
                await self.silent(unit)
                await self.step()
                self.assertEqual(unit.commands, [{"power": True, "fan": "low"}])


def choice(key, options):
    return {"key": key, "writable": True, "type": "text", "kind": "choice", "options": options, "available": True}


def number_setting(key, low, high, available=True):
    return {"key": key, "writable": True, "type": "number", "kind": "number", "min": low, "max": high,
            "available": available}


# protocol: (capabilities, settings as set before the clean, the same as the unit reports them after it)
SHAPES = {
    "AUX": (caps(), [switch("health", "Health"), switch("sleep", "Sleep"),
                     choice("vertical_louver", ["0", "1", "2", "3", "4", "5", "7"]),
                     number_setting("power_limit_value", 30, 100, available=False)],
            {"turbo": False, "health": True, "sleep": True, "clean": False, "vertical_louver": 3,
             "power_limit_value": 50},
            {"health": False, "sleep": False, "vertical_louver": 7, "power_limit_value": 100},
            {"health": True, "sleep": True, "vertical_louver": "3"}),
    "Haier": (caps("Haier", clean_extra=False, clean_command=True),
              [switch("power", "Power"), switch("health", "Health"), switch("lock_remote", "Lock"),
               choice("horizontal_louver", ["0", "3", "4"])],
              {"power": True, "health": True, "lock_remote": False, "horizontal_louver": 4, "self_clean": False},
              {"power": False, "health": False, "horizontal_louver": 0},
              {"health": True, "horizontal_louver": "4"}),
    "Midea": (caps("Midea", clean_extra=False, clean_command=True),
              [switch("freeze_protection", "Freeze protection"), switch("ieco", "iECO"),
               choice("swing_angle_v", ["1", "25", "50"])],
              {"eco": True, "freeze_protection": False, "ieco": True, "swing_angle_v": 25, "self_clean": False},
              {"eco": False, "ieco": False, "swing_angle_v": 50},
              {"eco": True, "ieco": True, "swing_angle_v": "25"}),
}


class RestoreAfterClean(AutoCase):
    """Owner, 2027-01-01: "it also never put it back to its initial mode after clean"."""

    def prepare(self):
        super().prepare()
        every_clean_holds(self)

    async def cleaning_unit(self, kind, mode="heat", run=True):
        """A unit of this kind with a clean of a rule started and reported as running; returns (unit, rule id)."""
        document, more, extras = SHAPES[kind][:3]
        document = dict(document, extras=document["extras"] + more)
        unit = await self.unit(document, online=False, mode=mode, target=24.0, fan="high", swing="vertical")
        unit.state["extras"] = dict(extras)
        await unit.online()
        number = await self.rule(unit, at="07:00", actions={"self_clean": True})
        await self.at(4, 7)
        if run:
            await self.run_clean(unit, kind)
        return unit, number

    async def run_clean(self, unit, kind):
        for seconds in (1, 21, 1):              # off or on is seen, the start, the running flag
            await self.step(seconds)
        if kind != "Midea" and not (await self.row(unit))["step"] in ("start", "running"):
            await unit.report()
            await self.step(21)
            await self.step(1)
        self.assertEqual((await self.row(unit))["step"], "running")

    async def row(self, unit, field="self_clean"):
        return next((p for p in await data.pending(self.db, self.user.id, unit.ref) if p["field"] == field), None)

    async def end_clean(self, unit, kind, **state):
        key = "clean" if kind == "AUX" else "self_clean"
        await unit.report(mode="off", extras={**SHAPES[kind][3], key: False}, **state)
        await self.step(1)

    async def after_hold(self, unit):
        """What is sent once the 10 minutes are over."""
        sent = len(unit.commands)
        self.clock.now += 601
        await unit.report()
        await self.step()
        await self.step(1)
        return unit.commands[sent:]

    async def test_a_unit_that_was_on_gets_its_settings_back(self):
        for kind in SHAPES:
            with self.subTest(kind=kind):
                self.clock.now = stamp(4, 6)
                unit, number = await self.cleaning_unit(kind)
                await self.end_clean(unit, kind, target=26.0, fan="auto", swing="off")
                back = {"power": True, "mode": "heat", "target": 24.0, "fan": "high", "swing": "vertical",
                        **SHAPES[kind][4]}
                held = await self.held(unit)
                self.assertEqual({k: held[k] for k in back}, back)
                self.assertNotIn("power_limit_value", held)             # not offered by this unit
                page = await (await self.user.call("GET", f"/api/v1/dongles/{unit.ref}/automations")).json()
                self.assertEqual({(p["restore"], p["sent"]) for p in page["pending"]}, {(True, False)})
                sent = await self.after_hold(unit)
                self.assertEqual(sent, [back])                          # only what differs, in one command
                await self.step(1)
                self.assertEqual(await self.held(unit), {})
                self.assertEqual((await self.held(unit, number))["last_result"], "self clean done")
                self.assertEqual(self.notices.sent, [])

    async def test_a_unit_that_was_off_stays_off(self):
        for kind in ("AUX", "Haier"):
            with self.subTest(kind=kind):
                self.clock.now = stamp(4, 6)
                unit, _ = await self.cleaning_unit(kind, mode="off")
                await self.end_clean(unit, kind)
                self.assertEqual(await self.held(unit), {"power": False})
                self.assertEqual(await self.after_hold(unit), [])
                self.assertEqual(await self.held(unit), {})

    async def test_midea_switched_on_for_the_clean_is_as_before_that(self):
        unit, number = await self.cleaning_unit("Midea", mode="off")
        self.assertEqual(unit.commands, [{"power": True}, {"clean_start": True}])
        await self.end_clean(unit, "Midea")
        self.assertEqual(await self.held(unit), {"power": False})
        await unit.report(mode="cool")                                  # found on after the clean
        self.assertEqual(await self.after_hold(unit), [{"power": False}])
        self.assertEqual((await self.held(unit, number))["last_result"], "self clean done")

    async def test_a_refused_start_puts_back_what_was_switched_for_it(self):
        unit = await self.unit(SHAPES["Midea"][0], mode="off")
        number = await self.rule(unit, at="07:00", actions={"self_clean": True})
        unit.replies = [(200, {}), (400, {"error": "not supported"})]
        await self.at(4, 7)
        await self.step(1)
        self.assertEqual((await self.held(unit, number))["last_result"], "refused: not supported")
        self.assertEqual(await self.held(unit), {"power": False})
        self.clock.now += 301                                           # the compressor's gap
        await unit.report()
        await self.step()
        await self.step(1)
        self.assertEqual(unit.commands[-1], {"power": False})
        self.assertNotIn("not put back", self.notices.sent[0][1])

    async def test_a_value_that_became_due_during_the_clean_wins(self):
        unit, _ = await self.cleaning_unit("AUX")
        await self.rule(unit, at="07:10", actions={"fan": "low", "target": 20})
        await self.at(4, 7, 10)
        await self.end_clean(unit, "AUX", target=26.0, fan="auto")
        sent = await self.after_hold(unit)
        self.assertEqual({k: sent[0][k] for k in ("power", "mode", "target", "fan")},
                         {"power": True, "mode": "heat", "target": 20, "fan": "low"})

    async def test_a_newer_mode_wins_and_the_rest_is_put_back(self):
        unit, _ = await self.cleaning_unit("AUX")
        await self.rule(unit, at="07:10", actions={"mode": "cool"})
        await self.at(4, 7, 10)
        await self.end_clean(unit, "AUX", fan="auto")
        sent = await self.after_hold(unit)
        self.assertEqual((sent[0]["mode"], sent[0]["power"], sent[0]["fan"]), ("cool", True, "high"))

    async def test_an_off_that_became_due_during_the_clean_wins(self):
        unit, _ = await self.cleaning_unit("AUX")
        await self.rule(unit, at="07:10", actions=OFF)
        await self.at(4, 7, 10)
        await self.end_clean(unit, "AUX")
        self.assertEqual(await self.held(unit), OFF)
        self.assertEqual(await self.after_hold(unit), [])

    async def test_an_on_that_became_due_during_the_clean_of_an_off_unit_wins(self):
        unit, _ = await self.cleaning_unit("AUX", mode="off")
        await self.rule(unit, at="07:10", actions=ON)
        await self.at(4, 7, 10)
        await self.end_clean(unit, "AUX")
        self.assertEqual(await self.held(unit), ON)
        self.assertEqual(await self.after_hold(unit), [ON])

    async def test_a_condition_due_during_the_clean_sees_the_unit_as_it_will_be(self):
        unit, _ = await self.cleaning_unit("AUX")
        await self.rule(unit, at="07:10", actions={"fan": "low"}, only_if={"power": "on"})
        await self.at(4, 7, 10)
        self.assertEqual((await self.held(unit))["fan"], "low")

    async def test_a_person_s_command_during_the_clean_is_not_undone(self):
        unit, _ = await self.cleaning_unit("AUX")
        await self.engine.accepted(self.user.id, unit.ref, {"temperature": 19, "health": True})
        await self.end_clean(unit, "AUX")
        held = await self.held(unit)
        self.assertEqual(held["fan"], "high")
        self.assertFalse({"target", "health"} & held.keys())
        await self.engine.accepted(self.user.id, unit.ref, {"power": "off"})
        self.assertEqual(await self.held(unit), {})

    async def test_a_person_s_off_during_the_clean_leaves_nothing_to_put_back(self):
        unit, _ = await self.cleaning_unit("Midea")
        await self.engine.accepted(self.user.id, unit.ref, {"mode": "off"})
        await self.end_clean(unit, "Midea")
        self.assertEqual(await self.held(unit), {})

    async def test_nothing_is_put_back_when_the_end_is_not_seen(self):
        unit, number = await self.cleaning_unit("Midea")
        del unit.state["extras"]["self_clean"]          # the property is not read again
        self.clock.now += 7201
        await unit.report(mode="off")
        await self.step()
        self.assertEqual((await self.held(unit, number))["last_result"], "the end of the self clean was not seen")
        self.assertEqual(await self.held(unit), {})
        self.assertEqual([n[1] for n in self.notices.sent],
                         ["Self clean: the end of the self clean was not seen. The unit was not put back as it was."])

    async def test_the_state_before_survives_a_server_restart(self):
        unit, _ = await self.cleaning_unit("AUX")
        self.engine = self.make_engine()
        await self.engine.refresh()
        await unit.online()
        await self.step()
        await self.end_clean(unit, "AUX")
        self.assertEqual((await self.held(unit))["mode"], "heat")

    async def test_a_second_clean_before_the_unit_was_put_back_keeps_how_it_was(self):
        unit, number = await self.cleaning_unit("AUX")
        await self.end_clean(unit, "AUX")
        response = await self.user.call("POST", f"/api/v1/dongles/{unit.ref}/automations/{number}/run")
        self.assertEqual(response.status, 200, await response.text())
        self.clock.now += 601           # a clean too waits out the 10 minutes
        await unit.report()
        await self.step()
        await self.run_clean(unit, "AUX")
        await self.end_clean(unit, "AUX")
        sent = await self.after_hold(unit)
        self.assertEqual((sent[0]["power"], sent[0]["mode"]), (True, "heat"))

    async def test_a_setting_to_be_put_back_can_be_cancelled(self):
        unit, _ = await self.cleaning_unit("Midea")
        await self.end_clean(unit, "Midea")
        for field in ("freeze_protection", "ieco"):         # longer than a rule's field names, and an extra
            response = await self.user.call("DELETE", f"/api/v1/dongles/{unit.ref}/automation-pending/{field}", {})
            self.assertEqual(response.status, 200, await response.text())
            self.assertNotIn(field, await self.held(unit))

    async def test_the_journal_says_what_a_running_clean_is_judged_by(self):
        with self.assertLogs("msbweb.automations", "INFO") as logged:
            unit, _ = await self.cleaning_unit("Midea")
            for _ in range(3):                                          # the same again: no further line
                await unit.report()
            await unit.report(mode="off", link=False)
            await unit.offline()
            await unit.online()
            await self.end_clean(unit, "Midea", link=True)
        text = "\n".join(logged.output)
        self.assertIn(f"self clean of {unit.ref}: step None -> start", text)
        self.assertIn(f"self clean of {unit.ref}: step start -> running", text)
        self.assertIn("online=True link=False valid=True off=True self_clean=True sterilize_clean=absent clean=absent",
                      text)
        self.assertIn(f"self clean of {unit.ref}: online=False", text)
        self.assertIn("step running ended: self clean done", text)
        said = [line.split(": ", 1)[1] for line in logged.output if ": online=" in line]
        self.assertFalse([a for a, b in zip(said, said[1:]) if a == b])     # a line only where something changed
        self.assertNotIn(unit.login, text)


class PowerGapAfterClean(AutoCase):
    """The 5 minutes between two automatic power changes, with the holds after a clean as they are."""
    cleaning_unit = RestoreAfterClean.cleaning_unit
    run_clean = RestoreAfterClean.run_clean
    row = RestoreAfterClean.row
    end_clean = RestoreAfterClean.end_clean

    async def test_a_clean_shorter_than_the_power_gap_is_put_back_at_once(self):
        """Owner, 2027-01-01: "Skip the wait after a clean" (an AUX unit cuts the dongle's power soon after it)."""
        unit, _ = await self.cleaning_unit("AUX")
        sent = len(unit.commands)
        await self.end_clean(unit, "AUX", target=26.0, fan="auto", swing="off")
        await self.step(1)
        self.assertLess(self.clock.now - stamp(4, 7), 300)
        back = {"power": True, "mode": "heat", "target": 24.0, "fan": "high", "swing": "vertical", **SHAPES["AUX"][4]}
        self.assertEqual(unit.commands[sent:], [back])
        self.assertEqual(await self.held(unit), {})
        # The put-back is a power change of its own: the next one of a rule waits the full time from it.
        put_back_at = self.clock.now
        await self.rule(unit, at="07:02", actions={"power": False})
        await self.at(4, 7, 2)
        self.assertEqual(unit.commands[sent + 1:], [])
        self.assertEqual(await self.held(unit), {"power": False})
        self.clock.now = put_back_at + 297
        await unit.report()
        await self.step()
        self.assertEqual(unit.commands[sent + 1:], [])
        await self.step(5)
        self.assertEqual(unit.commands[sent + 1:], [{"power": False}])

    async def test_a_newer_on_and_mode_go_out_with_the_put_back_at_once(self):
        """The rows that switch are a rule's newer ones, not marked; the marked target goes out with them."""
        unit, _ = await self.cleaning_unit("AUX")
        await self.rule(unit, at="07:01", actions={"power": True, "mode": "cool"})
        await self.at(4, 7, 1)
        held = await self.held(unit)
        self.assertEqual((held["power"], held["mode"]), (True, "cool"))
        sent = len(unit.commands)
        await self.end_clean(unit, "AUX", target=26.0)
        await self.step(1)
        self.assertLess(self.clock.now - stamp(4, 7), 300)
        merged = {"power": True, "mode": "cool", "target": 24.0, **SHAPES["AUX"][4]}
        self.assertEqual(unit.commands[sent:], [merged])
        self.assertEqual(await self.held(unit), {})
        # It switched the unit: the next ordinary switch waits the full time from it.
        merged_at = self.clock.now
        await self.rule(unit, at="07:02", actions={"power": False})
        await self.at(4, 7, 2)
        self.assertEqual(unit.commands[sent + 1:], [])
        self.assertEqual(await self.held(unit), {"power": False})
        self.clock.now = merged_at + 297
        await unit.report()
        await self.step()
        self.assertEqual(unit.commands[sent + 1:], [])
        await self.step(5)
        self.assertEqual(unit.commands[sent + 1:], [{"power": False}])

    async def test_an_ordinary_power_change_waits_for_the_gap(self):
        unit = await self.unit(mode="off")
        await self.rule(unit, at="07:00", actions={"power": True})
        await self.rule(unit, at="07:02", actions={"power": False})
        await self.at(4, 7)
        await self.step(1)
        await self.at(4, 7, 2)
        self.assertEqual(unit.commands, [{"power": True}])
        self.assertEqual(await self.held(unit), {"power": False})

    async def test_a_refused_start_is_undone_only_after_the_power_gap(self):
        unit = await self.unit(SHAPES["Midea"][0], mode="off")
        await self.rule(unit, at="07:00", actions={"self_clean": True})
        unit.replies = [(200, {}), (400, {"error": "not supported"})]
        await self.at(4, 7)
        await self.step(1)
        sent = len(unit.commands)
        await unit.report()
        await self.step(1)
        self.assertEqual(unit.commands[sent:], [])                      # no clean ran: the compressor's gap holds
        self.assertEqual(await self.held(unit), {"power": False})
        self.clock.now += 301                                           # past the 5 minutes from the switch on
        await unit.report()
        await self.step()
        await self.step(1)
        self.assertEqual(unit.commands[sent:], [{"power": False}])
        self.assertEqual(await self.held(unit), {})                     # confirmed by the unit's report


class Filter(AutoCase):
    async def dongle_document(self, unit):
        return await (await self.user.call("GET", f"/api/v1/dongles/{unit.ref}/automation-settings")).json()

    async def test_run_hours_and_one_reminder(self):
        unit = await self.unit()
        path = f"/api/v1/dongles/{unit.ref}"
        self.assertEqual((await self.user.call("PATCH", path + "/automation-settings", {"filter_hours": 20})).status,
                         200)
        for seconds in (60, 60, 900):                   # a long gap counts 180 s only
            self.clock.now += seconds
            await unit.report()
        await self.engine.save_run_hours()
        held = await data.dongle_settings(self.db, self.user.id, unit.ref)
        self.assertEqual(held["run_seconds"], 300)
        await data.add_run_seconds(self.db, self.user.id, unit.ref, 20 * 3600)
        for _ in range(2):
            self.clock.now += 60
            await unit.report()
            await self.engine.save_run_hours()
        self.assertEqual([n[1] for n in self.notices.sent], ["The filter has run 20 hours: clean it."])
        self.assertEqual((await self.user.call("POST", path + "/filter-reset")).status, 200)
        document = await self.dongle_document(unit)
        self.assertEqual((document["run_hours"], document["filter_due"]), (0, False))

    async def test_a_filter_rule_with_a_notice_takes_the_place_of_the_built_in_one(self):
        unit = await self.unit()
        await self.user.call("PATCH", f"/api/v1/dongles/{unit.ref}/automation-settings", {"filter_hours": 20})
        await self.rule(unit, trigger={"type": "filter"}, notify={"on": True, "text": "filter!"})
        await data.add_run_seconds(self.db, self.user.id, unit.ref, 20 * 3600)
        await unit.report()
        self.clock.now += 60
        await unit.report()
        await self.engine.save_run_hours()
        self.assertEqual([n[1] for n in self.notices.sent], ["filter!"])

    async def test_time_the_unit_is_off_does_not_count(self):
        unit = await self.unit(mode="off")
        for _ in range(3):
            self.clock.now += 60
            await unit.report()
        await self.engine.save_run_hours()
        self.assertEqual((await self.dongle_document(unit))["run_hours"], 0)
        self.assertEqual((await data.dongle_settings(self.db, self.user.id, unit.ref))["run_seconds"], 0)


class Load(AutoCase):
    async def test_two_thousand_dongles_with_a_rule_due_at_one_moment(self):
        due = stamp(4, 7)
        rule = {"name": "off", "enabled": True, "trigger": {"type": "time", "at": "07:00", "days": list(range(7))},
                "only_if": {"power": None, "from": None, "to": None}, "actions": {"power": False},
                "notify": {"on": False}}
        units = []
        for n in range(2000):
            login, ref = await self.fx.dongle(self.user.id, f"u{n}")
            number = await data.add_automation(self.db, self.user.id, ref, dict(rule, ref=ref))
            await data.update_automation(self.db, self.user.id, number, next_due=due)
            units.append((login, ref))
        self.clock.now = due
        await self.step()
        self.assertEqual(len(await data.pending_dongles(self.db)), 2000)
        self.assertEqual(await data.due_rules(self.db, due), [])


if __name__ == "__main__":
    unittest.main()


class ReviewFindings(AutoCase):
    """One test or more for each finding of the automations code review."""

    async def test_a_deadline_of_a_dongle_that_cannot_be_flushed_does_not_spin_the_engine(self):
        unit = await self.unit()
        number = await self.rule(unit, at="07:00", actions={"target": 20})
        unit.replies = [(409, {"error": "busy"})]
        await self.at(4, 7)
        await unit.offline()
        self.clock.now += 3600
        self.assertGreater(await self.engine._sleep_time(), 1)
        await unit.online()
        unit.replies = [(409, {"error": "busy"})] * 3
        await self.step()
        response = await self.user.call("DELETE", f"/api/v1/dongles/{unit.ref}/automations/{number}", {})
        self.assertEqual(response.status, 200)
        self.clock.now += 3600
        await self.step()                       # the flush of the emptied dongle, if any
        self.assertGreater(await self.engine._sleep_time(), 1)

    async def test_a_person_s_off_sent_as_text_drops_the_waiting_mode(self):
        for fields in ({"power": "off"}, {"power": "0"}, {"power": False}):
            with self.subTest(fields=fields):
                self.clock.now = stamp(4, 6)
                unit = await self.unit(mode="off")
                await self.rule(unit, at="07:00", actions={"mode": "heat"})
                await unit.offline()
                await self.at(4, 7)
                self.assertEqual(await self.held(unit), {"mode": "heat"})
                await self.engine.accepted(self.user.id, unit.ref, fields)
                self.assertEqual(await self.held(unit), {})

    async def test_a_person_s_clean_sent_as_text_drops_the_waiting_clean(self):
        for fields in ({"clean": "on"}, {"clean_start": "true"}):
            with self.subTest(fields=fields):
                self.clock.now = stamp(4, 6)
                unit = await self.unit()
                await self.rule(unit, at="07:00", actions={"self_clean": True})
                await unit.offline()
                await self.at(4, 7)
                await self.engine.accepted(self.user.id, unit.ref, fields)
                self.assertEqual(await self.held(unit), {})

    async def test_midea_that_is_off_is_switched_on_before_the_start(self):
        unit = await self.unit(caps("Midea", clean_extra=False, clean_command=True), mode="off")
        number = await self.rule(unit, at="07:00", actions={"self_clean": True})
        unit.applies = False
        await self.at(4, 7)
        self.assertEqual(unit.commands, [{"power": True}])
        await unit.report()                     # still off: no start yet
        await self.step(1)
        self.assertEqual(unit.commands, [{"power": True}])
        self.engine = self.make_engine()        # the step is kept over a restart
        await self.engine.refresh()
        unit.applies = True
        await unit.online()
        await unit.report(mode="cool")
        await self.step(1)
        self.assertEqual(unit.commands, [{"power": True}, {"clean_start": True}])
        await self.step(1)
        await unit.report(mode="off", extras={"self_clean": False})
        await self.step()
        self.assertEqual((await self.held(unit, number))["last_result"], "self clean done")

    async def test_a_power_condition_is_judged_once_for_a_firing(self):
        unit = await self.unit()
        await self.rule(unit, at="07:00", actions={"target": 22}, only_if={"power": "off"})
        await unit.offline()
        await self.at(4, 7)
        unit.state["mode"] = "off"
        await unit.online()
        await self.step()
        self.assertEqual((unit.commands, await self.held(unit)), ([], {"target": 22}))
        await unit.report(mode="cool")          # switched on by hand
        await self.step(1)
        self.assertEqual(unit.commands, [{"target": 22}])

    async def test_a_power_condition_judged_for_a_clean_holds_for_the_whole_firing(self):
        unit = await self.unit()
        await self.rule(unit, at="07:00", actions={"self_clean": True, "fan": "low"}, only_if={"power": "on"})
        await unit.offline()
        await self.at(4, 7)
        await unit.online()
        await self.step()                       # off for the clean
        await self.step(1)
        await self.step(25)
        await self.step(1)
        await unit.report(extras={"clean": False})
        await self.step(1)
        await unit.report()
        await self.step(601)
        await unit.report()
        await self.step()
        await self.step(1)                      # on again as before the clean, with the rule's fan
        self.assertEqual(unit.commands[-1], {"power": True, "mode": "cool", "fan": "low"})

    async def test_a_refresh_does_not_lose_a_dongle_queued_while_it_reads(self):
        unit = await self.unit()
        number = await self.rule(unit, at="07:00", actions=OFF)
        await unit.offline()
        read = data.pending_dongles

        async def read_then_fire(db):
            found = await read(db)
            self.clock.now = stamp(4, 7)
            await self.engine.fire(await data.automation(db, self.user.id, unit.ref, number), stamp(4, 7))
            return found

        with mock.patch.object(data, "pending_dongles", read_then_fire):
            await self.engine.refresh()
        await unit.online()
        await self.step()
        self.assertEqual(unit.commands, [OFF])

    async def test_disabled_and_enabled_twice_in_a_day_the_clock_rules_keep_a_next_time(self):
        unit = await self.unit()
        number = await self.rule(unit, at="07:00", actions=OFF)
        for turn in (1, 2):
            with self.subTest(turn=turn):
                await data.restart_rules_of_account(self.db, self.user.id)
                await self.step()
                self.assertEqual((await self.held(unit, number))["next_due"], stamp(4, 7))

    async def started_clean(self):
        unit = await self.unit(caps("Midea", clean_extra=False, clean_command=True))
        number = await self.rule(unit, at="07:00", actions={"self_clean": True})
        unit.cleans = False
        await self.at(4, 7)
        self.assertEqual(unit.commands, [{"clean_start": True}])
        return unit, number

    async def test_a_clean_that_ran_while_the_dongle_was_away_is_not_called_unreported(self):
        unit, number = await self.started_clean()
        await unit.offline()
        self.clock.now += 3600
        await unit.online()
        await self.step()
        self.assertEqual((await self.held(unit, number))["last_result"],
                         "start sent, the clean was not seen: the dongle was away")
        self.assertEqual(await self.held(unit), {})

    async def test_everything_waits_after_a_clean_also_across_a_server_restart(self):
        for ends_while_down in (False, True):
            with self.subTest(ends_while_down=ends_while_down):
                self.clock.now = stamp(4, 6)
                self.units.clear()
                self.engine = self.make_engine()
                unit = await self.unit(caps("Haier", clean_extra=False, clean_command=True))
                await self.rule(unit, at="07:00", actions={"target": 20})
                self.clock.now = stamp(4, 7)
                await unit.report(mode="off", extras={"clean": True})
                await self.step()
                if not ends_while_down:
                    await unit.report(mode="cool", extras={"clean": False})
                    await self.step(1)
                self.engine = self.make_engine()
                await self.engine.refresh()
                unit.state.update(mode="cool", extras={**unit.state["extras"], "clean": False})
                await unit.online()
                await self.step(30)
                self.assertEqual(unit.commands, [])
                self.clock.now += 600
                await unit.report()
                await self.step()
                self.assertEqual(unit.commands, [{"target": 20}])

    async def test_a_newer_on_ends_a_clean_that_has_not_started(self):
        unit = await self.unit()
        await self.rule(unit, at="07:00", actions={"self_clean": True})
        await self.rule(unit, at="08:00", actions=ON)
        await self.at(4, 7)
        self.assertEqual(unit.commands, [OFF])
        await unit.offline()
        await self.at(4, 8)
        self.assertEqual(await self.held(unit), ON)
        await unit.online()
        await self.step()
        self.assertEqual(unit.commands, [OFF, ON])


def refusing(unit, refuses):
    """The unit refuses these settings as the firmware does: the climate fields in one, then each extra in the order
    given, stopping at the first refusal, and says what it took before it."""
    plain = unit.command
    tries = []

    def command(message):
        keys = [k for k in message if k != "ref"]
        tries.append(keys)
        climate = [k for k in keys if k in ("power", "mode", "target", "fan", "swing")]
        taken, bad = [], next((k for k in climate if k in refuses), None)
        if bad is None:
            taken = list(climate)
            for key in (k for k in keys if k not in climate):
                if key in refuses:
                    bad = key
                    break
                taken.append(key)
        if bad is not None:
            more = {"error": refuses[bad]}
            if taken:
                unit.apply({k: message[k] for k in taken})
                applied = (["state"] if set(taken) & set(climate) else []) + [k for k in taken if k not in climate]
                more["applied"] = ",".join(applied)
            unit.replies = [(409, more)]
        plain(message)

    unit.command = command
    return tries


class RestoreReview(AutoCase):
    """The findings of the review of the restore after a clean."""

    def prepare(self):
        super().prepare()
        every_clean_holds(self)

    cleaning_unit = RestoreAfterClean.cleaning_unit
    run_clean = RestoreAfterClean.run_clean
    row = RestoreAfterClean.row
    end_clean = RestoreAfterClean.end_clean
    after_hold = RestoreAfterClean.after_hold

    async def settle_all(self, unit, times=4):
        for _ in range(times):
            await unit.report()
            await self.step(1)

    async def test_a_refused_restore_extra_is_dropped_and_holds_nothing_up(self):
        unit, number = await self.cleaning_unit("AUX")
        await self.end_clean(unit, "AUX", target=26.0)
        refusing(unit, {"health": "not allowed in this mode", "vertical_louver": "vertical swing is on"})
        await self.after_hold(unit)
        await self.settle_all(unit)
        self.assertEqual(await self.held(unit), {})
        for key, value in (("target", 24.0), ("sleep", True), ("fan", "high")):
            self.assertEqual({**unit.state, **unit.state["extras"]}[key], value, key)
        result = (await self.held(unit, number))["last_result"]
        self.assertTrue(result.startswith("self clean done; not put back: "), result)
        self.assertIn("health (not allowed in this mode)", result)
        self.assertIn("vertical_louver (vertical swing is on)", result)
        await self.rule(unit, at="09:00", actions={"power": False})
        await self.at(4, 9)
        self.assertEqual(unit.commands[-1], {"power": False})

    async def test_a_refused_restore_climate_value_does_not_stop_the_others(self):
        unit, number = await self.cleaning_unit("AUX")
        await self.end_clean(unit, "AUX", target=26.0, fan="auto")
        refusing(unit, {"fan": "no auto fan in fan mode"})
        await self.after_hold(unit)
        await self.settle_all(unit)
        self.assertEqual(await self.held(unit), {})
        self.assertEqual((unit.state["mode"], unit.state["target"], unit.state["fan"]), ("heat", 24.0, "auto"))
        self.assertTrue(unit.state["extras"]["health"])
        self.assertIn("fan (no auto fan in fan mode)", (await self.held(unit, number))["last_result"])

    async def test_a_restore_waits_while_the_dongle_is_busy(self):
        unit, number = await self.cleaning_unit("AUX")
        await self.end_clean(unit, "AUX", target=26.0)
        unit.replies = [(409, {"error": "an update is running"})]
        await self.after_hold(unit)
        self.assertIn("health", await self.held(unit))
        self.assertNotIn("not put back", (await self.held(unit, number))["last_result"])
        await self.step(31)
        await self.settle_all(unit)
        self.assertEqual(await self.held(unit), {})

    async def test_a_command_as_the_clean_ends_wins_over_the_restore(self):
        unit, _ = await self.cleaning_unit("AUX")
        real, tasks = self.engine._restore, []

        async def restore(*args):
            tasks.append(asyncio.create_task(self.engine.accepted(self.user.id, unit.ref, {"target": 22})))
            await asyncio.wait(tasks, timeout=0.2)
            await real(*args)

        self.engine._restore = restore
        await self.end_clean(unit, "AUX", target=22)
        await asyncio.gather(*tasks)
        self.assertEqual(len(tasks), 1)
        held = await self.held(unit)
        self.assertIn("fan", held)
        self.assertNotIn("target", held)

    async def clean_due_with_an_old_state(self, unit):
        number = await self.rule(unit, at="07:00", actions={"self_clean": True})
        self.clock.now = stamp(4, 6, 58)
        await unit.report()
        self.clock.now = stamp(4, 7)
        await self.step()
        return number

    async def test_the_state_to_put_back_is_asked_for_at_the_clean_start(self):
        unit = await self.unit(target=24.0)
        await self.clean_due_with_an_old_state(unit)
        self.assertEqual(unit.commands, [])
        self.clock.now += 1
        await unit.report(target=26.0)
        await self.step(1)
        self.assertEqual(json.loads((await self.row(unit))["before_state"])["target"], 26.0)
        self.assertEqual(unit.commands, [{"power": False}])

    async def test_a_state_that_does_not_come_is_not_waited_for_for_long(self):
        unit = await self.unit(target=24.0)
        await self.clean_due_with_an_old_state(unit)
        await self.step(5)
        self.assertEqual(json.loads((await self.row(unit))["before_state"])["target"], 24.0)
        self.assertEqual(unit.commands, [{"power": False}])

    async def test_a_state_older_than_a_persons_command_is_not_taken(self):
        unit = await self.unit(target=24.0)
        number = await self.rule(unit, at="07:00", actions={"self_clean": True})
        await unit.report()
        await self.engine.accepted(self.user.id, unit.ref, {"target": 26})
        response = await self.user.call("POST", f"/api/v1/dongles/{unit.ref}/automations/{number}/run")
        self.assertEqual(response.status, 200, await response.text())
        await self.step()
        self.assertEqual(unit.commands, [])
        self.clock.now += 1
        await unit.report(target=26.0)
        await self.step(1)
        self.assertEqual(json.loads((await self.row(unit))["before_state"])["target"], 26.0)

    def told(self):
        return [text for _, text, _ in self.notices.sent if "not put back" in text]

    async def during_the_hold(self):
        unit, number = await self.cleaning_unit("AUX")
        await self.end_clean(unit, "AUX", target=26.0)
        self.assertEqual(self.told(), [])
        return unit, number, f"/api/v1/dongles/{unit.ref}/automations/{number}"

    async def test_a_changed_rule_says_that_the_unit_is_not_put_back(self):
        for change in ({"actions": {"power": False}}, {"enabled": False}, None):
            with self.subTest(change=change):
                self.clock.now = stamp(4, 6)
                self.notices.sent.clear()
                unit, _, path = await self.during_the_hold()
                if change is None:
                    response = await self.user.call("DELETE", path)
                else:
                    body = {"name": "n", "trigger": {"type": "time", "at": "07:00", "days": list(range(7))},
                            "actions": {"self_clean": True}, **change}
                    response = await self.user.call("PATCH", path, body)
                self.assertEqual(response.status, 200, await response.text())
                self.assertEqual(await self.held(unit), {})
                self.assertEqual(len(self.told()), 1, self.notices.sent)

    async def test_a_new_time_zone_says_that_the_unit_is_not_put_back(self):
        unit, _, _ = await self.during_the_hold()
        await self.patch_account(timezone="America/Chicago")
        self.assertEqual(await self.held(unit), {})
        self.assertEqual(len(self.told()), 1, self.notices.sent)

    async def test_a_cancelled_clean_says_that_the_unit_is_not_put_back(self):
        unit, _ = await self.cleaning_unit("AUX")
        response = await self.user.call("DELETE", f"/api/v1/dongles/{unit.ref}/automation-pending/self_clean")
        self.assertEqual(response.status, 200, await response.text())
        self.assertEqual(len(self.told()), 1, self.notices.sent)

    async def test_nothing_to_put_back_gives_no_notice(self):
        unit, number = await self.cleaning_unit("AUX", mode="off")
        await self.end_clean(unit, "AUX")
        response = await self.user.call("DELETE", f"/api/v1/dongles/{unit.ref}/automations/{number}")
        self.assertEqual(response.status, 200, await response.text())
        self.assertEqual(self.told(), [])

    async def test_a_flag_that_keeps_being_repeated_holds_no_longer_than_a_clean_takes(self):
        unit = await self.unit(mode="off", extras={"clean": False})
        await self.rule(unit, at="07:00", actions={"power": True})
        self.clock.now = stamp(4, 6, 30)
        await unit.report(extras={"clean": True})
        while self.clock.now < stamp(4, 7, 44):
            self.clock.now += 120
            await unit.report()
            await self.step()
        self.assertEqual(unit.commands, [])
        for _ in range(3):
            self.clock.now += 60
            await unit.report()
            await self.step()
        self.assertEqual(unit.commands, [{"power": True}])

    async def test_a_removed_clean_is_not_logged_any_more(self):
        for way in ("rule", "cancel"):
            with self.subTest(way=way):
                self.clock.now = stamp(4, 6)
                unit, number = await self.cleaning_unit("AUX")
                path = (f"/api/v1/dongles/{unit.ref}/automations/{number}" if way == "rule"
                        else f"/api/v1/dongles/{unit.ref}/automation-pending/self_clean")
                response = await self.user.call("DELETE", path)
                self.assertEqual(response.status, 200, await response.text())
                with self.assertNoLogs("msbweb.automations", "INFO"):
                    await unit.report(mode="cool", extras={"clean": False})
                    await unit.offline()
