# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The app with the automations engine driven by hand: a clock that only moves when told, and dongles that answer over
the broker in memory as the firmware does."""
import asyncio
import datetime
import json
import zoneinfo
from unittest import mock

from tests.apphelper import AppCase
from msbweb import automations, data

NEW_YORK = zoneinfo.ZoneInfo("America/New_York")


def stamp(day, hour, minute=0, tz=NEW_YORK):
    """Unix seconds of a local time in January 2027; the 4th is a Monday."""
    return int(datetime.datetime(2027, 1, day, hour, minute, tzinfo=tz).timestamp())


def switch(key, name):
    return {"key": key, "writable": True, "type": "bool", "name": name, "available": True}


def caps(protocol="AUX", clean_extra=True, clean_command=None):
    document = {"protocol": protocol, "modes": ["off", "auto", "cool", "dry", "heat", "fan_only"],
                "fan_modes": ["auto", "low", "high"], "swing_modes": ["off", "vertical"],
                "target": {"min": 16, "max": 32, "step": 0.5}, "self_clean": True,
                "extras": [switch("turbo", "Turbo"), switch("eco", "Eco")]}
    if clean_extra:
        document["extras"].append(switch("clean", "Clean"))
    if clean_command is not None:
        document["clean_command"] = clean_command
    return document


def every_clean_holds(case):
    """For the tests of what happens while settings wait after a clean: AUX, whose shape they use, waits too. That AUX
    does not wait by itself has its own tests (test_review33)."""
    patch = mock.patch.dict(automations.CLEAN_HOLDS, clear=True)
    patch.start()
    case.addCleanup(patch.stop)


class Clock:
    def __init__(self, now):
        self.now = now

    def __call__(self):
        return self.now


class Notices:
    def __init__(self):
        self.sent = []
        self.entries = set()

    def send(self, account_id, ref, text, channels=None):
        self.sent.append((ref, text, channels))

    def entry(self, note):
        """A stored notice, taken once."""
        if note["id"] not in self.entries:
            self.entries.add(note["id"])
            channels = note["channels"]
            self.send(note["account_id"], note["ref"], note["text"], None if channels is None else channels.split(","))


class Unit:
    """One dongle: what it reports and how it answers a command."""

    def __init__(self, case, login, ref, document):
        self.case, self.login, self.ref, self.caps = case, login, ref, document
        self.state = {"protocol": document["protocol"], "link": True, "valid": True, "mode": "cool", "target": 24,
                      "fan": "auto", "swing": "off", "room": 21.0, "cmd_seq": 10, "error_keys": [],
                      "extras": {"turbo": False, "eco": False, "clean": False}}
        self.commands = []          # the fields of each command, in order
        self.replies = []           # (status, extra reply keys) for the next commands; else 200
        self.applies = True         # a command taken changes the state and is reported
        self.cleans = True          # a clean start shows a running flag
        self.seq = 10

    def send(self, kind, value):
        payload = value if isinstance(value, bytes) else json.dumps(value).encode()
        self.case.broker.deliver(f"msb/d/{self.login}/up/{kind}", payload)

    async def online(self):
        self.send("online", b"1")
        self.send("caps", self.caps)
        await self.report()

    async def offline(self):
        self.send("online", b"0")
        await self.case.services.store.drain()

    async def report(self, **changes):
        extras = changes.pop("extras", {})
        self.state.update(changes)
        self.state["extras"] = {**self.state["extras"], **extras}
        self.send("state", self.state)
        await self.case.services.store.drain()

    def command(self, message):
        reference = message.pop("ref")
        self.commands.append(message)
        status, more = self.replies.pop(0) if self.replies else (200, {})
        reply = {"ref": reference, "status": status, **more}
        if status == 200:
            self.seq += 1
            reply["seq"] = self.seq
        asyncio.get_running_loop().call_soon(self.send, "result", reply)
        if status == 200 and self.applies:
            self.apply(message)
            asyncio.get_running_loop().call_soon(self.send, "state", json.loads(json.dumps(self.state)))

    def apply(self, fields):
        self.state["cmd_seq"] = self.seq
        for key, value in fields.items():
            if key == "power":
                self.state["mode"] = fields.get("mode", "cool") if value else "off"
            elif key in ("mode", "target", "fan", "swing"):
                self.state[key] = value
            elif key == "clean_start":
                if self.cleans:
                    self.state["extras"] = {**self.state["extras"], "self_clean": True}
            elif key != "clean" or self.cleans:
                self.state["extras"] = {**self.state["extras"], key: value}


class AutoCase(AppCase):
    def prepare(self):
        self.clock = Clock(stamp(4, 6))
        self.units = {}
        self.notices = Notices()
        self.services.store.clock = self.clock
        publish = self.broker.publish

        def published(topic, payload):
            publish(topic, payload)
            parts = topic.split("/")
            if parts[3:] == ["down", "cmd"] and parts[2] in self.units:
                self.units[parts[2]].command(json.loads(payload))

        self.broker.publish = published
        self.engine = self.make_engine()

        async def idle(ready=None):
            await asyncio.Event().wait()

        self.engine.run = idle

    def make_engine(self):
        """A new engine over the same database, as after a server restart."""

        async def pause(seconds):
            self.clock.now += seconds

        s = self.services
        engine = automations.Automations(self.db, s.store, s.commands, self.notices, clock=self.clock,
                                         monotonic=self.clock, synchronised=lambda: True, pause=pause)
        s.automations = s.store.automations = engine
        return engine

    async def asyncSetUp(self):
        await super().asyncSetUp()
        self.user = await self.sign_in("alice")
        await self.patch_account(timezone="America/New_York", latitude=40.71, longitude=-74.01)

    async def patch_account(self, **body):
        response = await self.user.call("PATCH", "/api/v1/automation-settings", body)
        self.assertEqual(response.status, 200, await response.text())

    async def unit(self, document=None, online=True, **state):
        login, ref = await self.dongle(self.user)
        unit = self.units[login] = Unit(self, login, ref, document or caps())
        unit.state.update(state)
        if online:
            await unit.online()
        return unit

    async def rule(self, unit, trigger=None, at=None, days=None, status=200, **more):
        trigger = trigger or {"type": "time", "at": at, "days": list(range(7)) if days is None else days}
        body = {"name": more.pop("name", f"rule {trigger.get('at', trigger['type'])}"), "trigger": trigger, **more}
        response = await self.user.call("POST", f"/api/v1/dongles/{unit.ref}/automations", body)
        self.assertEqual(response.status, status, await response.text())
        return (await response.json()).get("id")

    async def held(self, unit, rule_id=None):
        """The waiting settings of a unit as {field: value}, or one rule's row."""
        if rule_id:
            return await data.automation(self.db, self.user.id, unit.ref, rule_id)
        return {p["field"]: json.loads(p["value"])
                for p in await data.pending(self.db, self.user.id, unit.ref)}

    async def step(self, seconds=0):
        """The clock moves on, then the engine does one pass and everything it started ends."""
        self.clock.now += seconds
        await self.engine.tick()
        await self.engine.settle()
        await self.services.store.drain()

    async def at(self, day, hour, minute=0):
        self.clock.now = stamp(day, hour, minute)
        for unit in self.units.values():
            if self.services.store.online(await data.dongle(self.db, self.user.id, unit.ref)):
                await unit.report()
        await self.step()
