# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""When clock and sun rules fire, in a person's time zone. Pure functions: every time is unix seconds in UTC.

A day of the week is 0 for Sunday to 6 for Saturday, as on the dongle. A local time that a clock change skips fires at
the first moment after the gap, a repeated one at its first occurrence only.
"""
import datetime
import zoneinfo

from msbweb import sun

UTC = datetime.timezone.utc
SEARCH_DAYS = 366      # how far ahead a sunrise or sunset is looked for


def zone(name):
    """The ZoneInfo of an IANA name, or None where the name is none."""
    if not isinstance(name, str) or not 0 < len(name) <= 64:
        return None
    try:
        return zoneinfo.ZoneInfo(name)
    except (zoneinfo.ZoneInfoNotFoundError, ValueError, OSError):
        return None


def local(when, tz):
    return datetime.datetime.fromtimestamp(when, tz)


def weekday(day):
    return (day.weekday() + 1) % 7


def parse_clock(text):
    """"HH:MM" as (hour, minute), or None."""
    if not isinstance(text, str) or len(text) != 5 or text[2] != ":":
        return None
    hour, minute = text[:2], text[3:]
    if not (hour.isascii() and hour.isdigit() and minute.isascii() and minute.isdigit()):
        return None
    hour, minute = int(hour), int(minute)
    return (hour, minute) if hour < 24 and minute < 60 else None


def resolve(day, clock, tz):
    """The instant of the local time `clock` ("HH:MM") on `day`."""
    hour, minute = parse_clock(clock)
    wanted = datetime.datetime(day.year, day.month, day.day, hour, minute)
    first = wanted.replace(tzinfo=tz, fold=0)
    stamp = int(first.timestamp())
    if local(stamp, tz).replace(tzinfo=None) == wanted:
        return stamp                                      # also the first of a repeated time
    # Skipped: the instant the offset changes. Between the two readings of the time lies the change.
    low = int(wanted.replace(tzinfo=tz, fold=1).timestamp())
    high = stamp
    after = local(high, tz).utcoffset()
    while high - low > 1:
        middle = (low + high) // 2
        if local(middle, tz).utcoffset() == after:
            high = middle
        else:
            low = middle
    return high


def in_window(when, start, end, tz):
    """Whether the local time of `when` is in [start, end); a window that ends before it starts runs over midnight."""
    moment = local(when, tz)
    minutes = moment.hour * 60 + moment.minute
    first, last = (h * 60 + m for h, m in (parse_clock(start), parse_clock(end)))
    if first <= last:
        return first <= minutes < last
    return minutes >= first or minutes < last


def _date(text):
    return datetime.date.fromisoformat(text) if text else None


def next_clock(clock, days, tz, after, last_date=None):
    """(instant, local date) of the first firing later than `after` on a date later than `last_date`."""
    done = _date(last_date)
    day = local(after, tz).date() - datetime.timedelta(days=1)
    if done and done > day:
        day = done
    for _ in range(16):
        if weekday(day) in days and (done is None or day > done):
            when = resolve(day, clock, tz)
            if when > after:
                return when, day.isoformat()
        day += datetime.timedelta(days=1)
    return None


def last_clock(clock, days, tz, since, until, last_date=None):
    """(instant, local date) of the latest firing in [since, until], for a run that was missed, or None."""
    done = _date(last_date)
    day = local(until, tz).date() + datetime.timedelta(days=1)
    for _ in range(16):
        if weekday(day) in days and (done is None or day > done):
            when = resolve(day, clock, tz)
            if when <= until:
                return (when, day.isoformat()) if when >= since else None
        day -= datetime.timedelta(days=1)
    return None


def _sun_day(day, which, offset_min, days, tz, place, done):
    """(instant with offset, local date of the event) of one solar day, or None where it does not count."""
    at = sun.event(day, place[0], place[1], which)
    if at is None:
        return None
    date = local(at, tz).date()
    if weekday(date) not in days or (done is not None and date <= done):
        return None
    return at + offset_min * 60, date.isoformat()


def next_sun(which, offset_min, days, tz, place, after, last_date=None):
    """As next_clock, for sunrise or sunset at place (latitude, longitude). None: no such event within a year."""
    done = _date(last_date)
    day = local(after, tz).date() - datetime.timedelta(days=2)
    for _ in range(SEARCH_DAYS + 2):
        found = _sun_day(day, which, offset_min, days, tz, place, done)
        if found and found[0] > after:
            return found
        day += datetime.timedelta(days=1)
    return None


def last_sun(which, offset_min, days, tz, place, since, until, last_date=None):
    """As last_clock, for sunrise or sunset. Searched back to `since`: weeks of polar day or night lie between two of
    them in the far north and south."""
    done = _date(last_date)
    day = local(until, tz).date() + datetime.timedelta(days=2)
    first = local(since, tz).date() - datetime.timedelta(days=2)
    while day >= first:
        found = _sun_day(day, which, offset_min, days, tz, place, done)
        if found and found[0] <= until:
            return found if found[0] >= since else None
        day -= datetime.timedelta(days=1)
    return None
