# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Sunrise and sunset from the usual solar position formulas (NOAA's). No outside service.

An event belongs to the "solar day" of a UTC date: the one whose solar noon at the place is nearest to 12:00 UTC of
that date minus four minutes a degree of east longitude. The caller asks which local date the instant falls on.
"""
import calendar
import math

ZENITH = 90.833      # the sun's upper edge on the horizon, refraction included
EVENTS = ("rise", "set")


def _solar(unix):
    """(declination in degrees, equation of time in minutes) at an instant."""
    t = (unix / 86400.0 + 2440587.5 - 2451545.0) / 36525.0
    mean_long = math.radians((280.46646 + t * (36000.76983 + 0.0003032 * t)) % 360.0)
    anomaly = math.radians(357.52911 + t * (35999.05029 - 0.0001537 * t))
    eccentricity = 0.016708634 - t * (0.000042037 + 0.0000001267 * t)
    centre = (math.sin(anomaly) * (1.914602 - t * (0.004817 + 0.000014 * t))
              + math.sin(2 * anomaly) * (0.019993 - 0.000101 * t) + math.sin(3 * anomaly) * 0.000289)
    omega = math.radians(125.04 - 1934.136 * t)
    apparent = math.radians(math.degrees(mean_long) + centre - 0.00569 - 0.00478 * math.sin(omega))
    obliquity = 23 + (26 + (21.448 - t * (46.815 + t * (0.00059 - t * 0.001813))) / 60) / 60
    obliquity = math.radians(obliquity + 0.00256 * math.cos(omega))
    declination = math.degrees(math.asin(math.sin(obliquity) * math.sin(apparent)))
    y = math.tan(obliquity / 2) ** 2
    equation = 4 * math.degrees(
        y * math.sin(2 * mean_long) - 2 * eccentricity * math.sin(anomaly)
        + 4 * eccentricity * y * math.sin(anomaly) * math.cos(2 * mean_long)
        - 0.5 * y * y * math.sin(4 * mean_long) - 1.25 * eccentricity ** 2 * math.sin(2 * anomaly))
    return declination, equation


def event(day, latitude, longitude, which):
    """The sunrise or sunset ("rise" or "set") of the solar day `day` (a datetime.date) as unix seconds, or None where
    the sun stays above or below the horizon that day."""
    if which not in EVENTS:
        raise ValueError(which)
    midnight = calendar.timegm(day.timetuple())
    when = midnight + (720 - 4 * longitude) * 60
    # Twice: the second pass takes the sun's position at the time the first one found.
    for _ in range(2):
        declination, equation = _solar(when)
        latitude_r, declination_r = math.radians(latitude), math.radians(declination)
        bottom = math.cos(latitude_r) * math.cos(declination_r)
        if not bottom:
            return None
        cos_hour = math.cos(math.radians(ZENITH)) / bottom - math.tan(latitude_r) * math.tan(declination_r)
        if not -1.0 <= cos_hour <= 1.0:
            return None
        hour = math.degrees(math.acos(cos_hour))
        noon = 720 - 4 * longitude - equation
        when = midnight + (noon - 4 * hour if which == "rise" else noon + 4 * hour) * 60
    return int(round(when))
