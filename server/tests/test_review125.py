# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Regression tests for the 125th review of the server: the hour's pause outlives a server restart."""
import asyncio
import unittest
from unittest import mock

from tests import SERVER, dbfixture
from tests.autohelper import AutoCase, stamp
from msbweb import data



def stem(event):
    """A pause's event id without its random last part."""
    return event.rsplit(":", 1)[0]


def away(*_, **__):
    raise ConnectionError("the database is away")


class Pause(AutoCase):
    async def tripped(self):
        """A unit whose rule is due at 07:00 with twelve commands counted already, the oldest about to leave."""
        unit = await self.unit()
        await self.rule(unit, at="07:00", actions={"target": 20})
        for _ in range(12):
            self.engine.hour.add(unit.ref, stamp(4, 7) - 3599)
        return unit

    async def restart(self, unit):
        self.engine = self.make_engine()
        await self.engine.refresh()
        await unit.online()

    async def stored(self, unit):
        """(end of the pause, events of its notices not in the outbox yet)"""
        row = await data.dongle_settings(self.db, self.user.id, unit.ref)
        events = [stem(n["event"]) for n in await data.pause_notices(self.db) if n["ref"] == unit.ref]
        return row["paused_until"], events

    async def until(self, unit, seconds):
        """The clock goes to seconds after 07:00 and the engine does a pass."""
        self.clock.now = stamp(4, 7) + seconds
        await unit.report()
        await self.step()

    def told(self):
        return [text for _, text, _ in self.notices.sent if "paused for an hour" in text]

    async def test_a_restart_keeps_the_end_of_the_pause(self):
        unit = await self.tripped()
        await self.at(4, 7)
        self.assertEqual((unit.commands, len(self.told())), ([], 1))
        self.assertEqual(await self.stored(unit), (stamp(4, 8), []))
        self.clock.now = stamp(4, 7) + 1200
        await self.restart(unit)
        for seconds in (1200, 2400, 3598):
            await self.until(unit, seconds)
        self.assertEqual((unit.commands, await self.held(unit)), ([], {"target": 20}))
        await self.until(unit, 3600)
        self.assertEqual(unit.commands, [{"target": 20}])          # not an hour after the restart
        self.assertEqual(len(self.told()), 1)

    async def test_a_notice_not_stored_yet_is_told_once_after_a_restart(self):
        unit = await self.tripped()
        with mock.patch.object(data, "add_outbox", side_effect=away):
            with self.assertLogs("msbweb.automations", "WARNING"):
                await self.at(4, 7)
                self.clock.now += 60
                await self.restart(unit)
                await self.step()
        self.assertEqual((self.told(), await data.outbox(self.db)), ([], []))
        self.assertEqual(await self.stored(unit), (stamp(4, 8), [f"paused:{stamp(4, 7)}"]))
        await self.step(2)                                          # the database is back
        await self.restart(unit)
        await self.step(2)
        self.assertEqual(len(self.told()), 1)
        events = [row["event"] for row in await data.outbox(self.db)]
        self.assertEqual([stem(event) for event in events], [f"paused:{stamp(4, 7)}"])
        self.assertRegex(events[0], r":[0-9a-f]{8}\Z")
        self.assertEqual(await self.stored(unit), (stamp(4, 8), []))
        self.assertEqual(unit.commands, [])

    async def test_a_pause_that_cannot_be_written_sends_nothing_and_is_written_later(self):
        unit = await self.tripped()
        real = data.set_dongle_settings

        async def write(db, account_id, ref, **columns):
            if "paused_until" in columns:
                away()
            await real(db, account_id, ref, **columns)

        with mock.patch.object(data, "set_dongle_settings", write):
            with self.assertLogs("msbweb.automations", "WARNING"):
                await self.at(4, 7)
                await self.until(unit, 30)
        self.assertEqual((unit.commands, self.told(), await self.stored(unit)), ([], [], (None, [])))
        await self.until(unit, 60)
        self.assertEqual(await self.stored(unit), (stamp(4, 8), []))
        self.assertEqual((unit.commands, len(self.told())), ([], 1))

    async def test_two_writes_of_one_pause_at_once_do_not_bring_the_notice_back(self):
        unit = await self.tripped()
        real, writes = data.set_dongle_settings, []

        async def refuse(db, account_id, ref, **columns):
            if "paused_until" in columns:
                away()
            await real(db, account_id, ref, **columns)

        with mock.patch.object(data, "set_dongle_settings", refuse):
            with self.assertLogs("msbweb.automations", "WARNING"):
                await self.at(4, 7)                               # latched, nothing written

        async def write(db, account_id, ref, **columns):
            writes.append(ref)
            if len(writes) == 2:
                await asyncio.sleep(0.3)                          # ends after the first one has moved the notice
            await real(db, account_id, ref, **columns)

        with mock.patch.object(data, "set_dongle_settings", write):
            await asyncio.gather(self.engine._store_pause(unit.ref), self.engine._store_pause(unit.ref))
        self.assertEqual(await self.stored(unit), (stamp(4, 8), []))
        await self.restart(unit)
        await self.step(2)
        self.assertEqual(len(self.told()), 1)

    async def test_a_second_pause_keeps_the_warning_of_the_first(self):
        unit = await self.tripped()
        with mock.patch.object(data, "add_outbox", side_effect=away):
            with self.assertLogs("msbweb.automations", "WARNING"):
                await self.at(4, 7)
                self.assertEqual(unit.commands, [])
                for _ in range(12):                                 # the hour is full again when the first pause ends
                    self.engine.hour.add(unit.ref, stamp(4, 8) - 1)
                await self.until(unit, 3600)
                await self.until(unit, 3660)
        self.assertEqual((unit.commands, self.told(), await data.outbox(self.db)), ([], [], []))
        await self.step(2)                                          # the outbox takes writes again
        events = [f"paused:{stamp(4, 7)}", f"paused:{stamp(4, 8)}"]
        self.assertEqual(sorted(stem(row["event"]) for row in await data.outbox(self.db)), events)
        self.assertEqual(len(self.told()), 2)
        await self.restart(unit)
        await self.until(unit, 7199)
        self.assertEqual((unit.commands, len(self.told())), ([], 2))    # the second pause holds to its own end
        self.assertEqual(sorted(stem(row["event"]) for row in await data.outbox(self.db)), events)
        await self.until(unit, 7200)
        self.assertEqual(unit.commands, [{"target": 20}])

    async def test_a_clock_set_back_does_not_merge_two_warnings(self):
        """127th review: the wall clock is set back, and the limit trips again in the second of the earlier trip."""
        unit = await self.tripped()
        ahead = 0
        self.engine.monotonic = lambda: self.clock.now + ahead
        with mock.patch.object(data, "add_outbox", side_effect=away):
            with self.assertLogs("msbweb.automations", "WARNING"):
                await self.at(4, 7)
                ahead = 3600                                        # an hour has passed, the clock reads 07:00 again
                for _ in range(12):
                    self.engine.hour.add(unit.ref, stamp(4, 8) - 1)
                self.clock.now = stamp(4, 7)
                await unit.report()
                await self.step()
        self.assertEqual((unit.commands, self.told(), await data.outbox(self.db)), ([], [], []))
        await self.step(2)                                          # the outbox takes writes again
        await self.step(2)
        events = [row["event"] for row in await data.outbox(self.db)]
        self.assertEqual((len(events), len(set(events)), len(self.told())), (2, 2, 2))
        self.assertEqual([stem(event) for event in events], [f"paused:{stamp(4, 7)}"] * 2)

    async def test_the_end_of_the_pause_clears_it(self):
        unit = await self.tripped()
        await self.at(4, 7)
        self.assertEqual((await self.stored(unit))[0], stamp(4, 8))
        await self.until(unit, 3600)
        self.assertEqual(await self.stored(unit), (None, []))
        self.assertEqual(unit.commands, [{"target": 20}])

    async def test_a_pause_over_while_the_server_was_down_is_cleared(self):
        unit = await self.tripped()
        await self.at(4, 7)
        self.assertEqual((await self.stored(unit))[0], stamp(4, 8))
        self.clock.now = stamp(4, 9)
        await self.restart(unit)
        await self.step()
        self.assertEqual(await self.stored(unit), (None, []))
        self.assertEqual(unit.commands, [{"target": 20}])

    async def test_a_new_login_keeps_the_pause_and_a_removed_dongle_takes_it_along(self):
        unit = await self.tripped()
        await self.at(4, 7)
        self.engine.forget(unit.login, unit.ref)
        await unit.online()
        await self.step(2)
        self.assertEqual(unit.commands, [])
        await data.delete_dongle_row(self.db, self.user.id, unit.ref)
        self.assertEqual(await data.paused_dongles(self.db), [])


class Schema009(AutoCase):
    async def test_a_schema_8_database_keeps_every_row_and_the_step_repeats(self):
        unit = await self.unit()
        await self.rule(unit, at="07:00", actions={"target": 20})
        await data.set_dongle_settings(self.db, self.user.id, unit.ref, run_seconds=77, filter_hours=250)
        await data.add_outbox(self.db, self.user.id, unit.ref, "e", "hello", None, 1)
        tables = ("accounts", "devices", "dongle_settings", "automations", "notice_outbox")

        async def everything():
            return {table: await self.db.fetch(f"SELECT * FROM {table} ORDER BY 1") for table in tables}

        async with self.fx.admin.cursor() as cursor:
            await cursor.execute("ALTER TABLE dongle_settings DROP COLUMN IF EXISTS paused_until")
            await cursor.execute("DROP TABLE IF EXISTS pause_notices")
        before = await everything()
        self.assertEqual(before["dongle_settings"][0]["run_seconds"], 77)
        text = (SERVER / "schema" / "009.sql").read_text(encoding="utf-8")
        async with self.fx.admin.cursor() as cursor:
            for _ in range(2):
                await cursor.execute("DELETE FROM schema_version WHERE version = 9")
                for statement in dbfixture.statements(text):
                    await cursor.execute(statement)
        after = await everything()
        self.assertIsNone(after["dongle_settings"][0].pop("paused_until"))
        self.assertEqual(await data.pause_notices(self.db), [])
        self.assertEqual(after, before)
        rows = await self.db.fetch("SELECT MAX(version) AS newest FROM schema_version")
        self.assertEqual(rows[0]["newest"], 9)


if __name__ == "__main__":
    unittest.main()
