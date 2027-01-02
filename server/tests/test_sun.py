# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Sunrise, sunset and clock times: published almanac values, polar days, clock changes.

The reference values are the US Naval Observatory's (aa.usno.navy.mil, "Complete Sun and Moon Data for One Day"), in
UTC, read on 2027-01-01.
"""
import calendar
import datetime
import unittest
import zoneinfo

from tests import SERVER  # noqa: F401  (puts msbweb on the path)
from msbweb import sun, timing

NEW_YORK = zoneinfo.ZoneInfo("America/New_York")
EVERY = list(range(7))
TROMSO = (69.65, 18.96)


def utc(year, month, day, hour, minute):
    return calendar.timegm((year, month, day, hour, minute, 0))


def local(year, month, day, hour, minute, tz=NEW_YORK):
    return int(datetime.datetime(year, month, day, hour, minute, tzinfo=tz).timestamp())


class Almanac(unittest.TestCase):
    def near(self, day, place, which, expected, minutes=3):
        found = sun.event(day, place[0], place[1], which)
        self.assertIsNotNone(found)
        self.assertLessEqual(abs(found - expected), minutes * 60, (day, which, found - expected))

    def test_published_values(self):
        d = datetime.date
        self.near(d(2026, 6, 21), (40.71, -74.01), "rise", utc(2026, 6, 21, 9, 25))
        self.near(d(2026, 12, 21), (51.51, -0.13), "rise", utc(2026, 12, 21, 8, 4))
        self.near(d(2026, 12, 21), (51.51, -0.13), "set", utc(2026, 12, 21, 15, 53))
        self.near(d(2026, 3, 20), (-33.87, 151.21), "set", utc(2026, 3, 20, 8, 7))
        self.near(d(2026, 3, 21), (-33.87, 151.21), "rise", utc(2026, 3, 20, 19, 59))
        self.near(d(2026, 6, 21), (21.31, -157.86), "rise", utc(2026, 6, 21, 15, 50))
        # The first days after the polar night, where a small error in the angle moves the time much.
        self.near(d(2027, 1, 20), TROMSO, "rise", utc(2027, 1, 20, 9, 38), minutes=6)
        self.near(d(2027, 1, 20), TROMSO, "set", utc(2027, 1, 20, 12, 13), minutes=6)

    def test_polar_night_and_day(self):
        for day in (datetime.date(2026, 12, 21), datetime.date(2026, 6, 21), datetime.date(2027, 1, 13)):
            self.assertIsNone(sun.event(day, *TROMSO, "rise"))

    def test_the_search_goes_on_to_the_next_event(self):
        oslo = zoneinfo.ZoneInfo("Europe/Oslo")
        when, date = timing.next_sun("rise", 0, EVERY, oslo, TROMSO, utc(2026, 12, 21, 0, 0))
        self.assertTrue("2027-01-14" <= date <= "2027-01-17", date)

    def test_the_date_is_the_event_s_before_the_offset(self):
        when, date = timing.next_sun("set", 180, [5], NEW_YORK, (40.71, -74.01), local(2027, 6, 1, 0, 0))
        self.assertEqual(date, "2027-06-04")                       # a Friday; the sunset plus 3 h is still that day
        self.assertGreater(when, local(2027, 6, 4, 22, 0))
        # Once fired for that date, the next is a week on.
        again = timing.next_sun("set", 180, [5], NEW_YORK, (40.71, -74.01), when - 7200, last_date=date)
        self.assertEqual(datetime.date.fromisoformat(again[1]) - datetime.date.fromisoformat(date),
                         datetime.timedelta(days=7))

    def test_a_zone_far_from_its_meridian(self):
        tz = zoneinfo.ZoneInfo("Asia/Kashgar")
        when, date = timing.next_sun("rise", 0, EVERY, tz, (39.47, 75.99), local(2027, 3, 1, 0, 0, tz))
        self.assertEqual(date, "2027-03-01")

    def test_the_latest_missed_event(self):
        found = timing.last_sun("set", 0, EVERY, NEW_YORK, (40.71, -74.01), local(2027, 1, 1, 0, 0),
                                local(2027, 1, 5, 12, 0))
        self.assertEqual(found[1], "2027-01-04")


class Clocks(unittest.TestCase):
    def test_a_time_the_clock_skips_fires_after_the_gap(self):
        # 14 March 2027: 02:00 becomes 03:00 in New York.
        self.assertEqual(timing.resolve(datetime.date(2027, 3, 14), "02:30", NEW_YORK), utc(2027, 3, 14, 7, 0))

    def test_a_repeated_time_fires_once(self):
        # 7 November 2027: 01:30 comes twice.
        first = utc(2027, 11, 7, 5, 30)
        found = timing.next_clock("01:30", EVERY, NEW_YORK, utc(2027, 11, 7, 4, 0))
        self.assertEqual(found, (first, "2027-11-07"))
        self.assertEqual(timing.next_clock("01:30", EVERY, NEW_YORK, first, found[1])[1], "2027-11-08")
        self.assertEqual(timing.next_clock("01:30", EVERY, NEW_YORK, first + 600)[1], "2027-11-08")

    def test_windows_over_midnight(self):
        self.assertTrue(timing.in_window(local(2027, 1, 4, 23, 0), "22:00", "06:00", NEW_YORK))
        self.assertTrue(timing.in_window(local(2027, 1, 4, 5, 59), "22:00", "06:00", NEW_YORK))
        self.assertFalse(timing.in_window(local(2027, 1, 4, 6, 0), "22:00", "06:00", NEW_YORK))

    def test_missed_times(self):
        self.assertEqual(timing.last_clock("07:00", EVERY, NEW_YORK, local(2027, 1, 1, 7, 0),
                                           local(2027, 1, 4, 6, 0))[1], "2027-01-03")
        self.assertIsNone(timing.last_clock("07:00", EVERY, NEW_YORK, local(2027, 1, 4, 8, 0),
                                            local(2027, 1, 4, 9, 0)))

    def test_zones(self):
        self.assertIsNotNone(timing.zone("Europe/Berlin"))
        for bad in ("Mars/Olympus", "../etc/passwd", "", None, "x" * 65):
            self.assertIsNone(timing.zone(bad))


if __name__ == "__main__":
    unittest.main()
