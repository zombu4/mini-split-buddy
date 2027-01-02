# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""What an automation rule may hold, and what a dongle may be given, from its capability document.

Checked when a rule is saved and again before each send. Unknown keys are refused.
"""
import math

from msbweb import timing

TRIGGERS = ("time", "sun", "room", "clean", "filter")
FLAGS = ("eco", "turbo", "sleep")
# The settings a rule may make, in the order they are shown.
FIELDS = ("power", "mode", "target", "fan", "swing", *FLAGS, "self_clean")
CHANNELS = ("web", "push", "mail")
VALUE_LENGTH = 16          # automation_pending.value, as JSON
NAME_LENGTH, TEXT_LENGTH = 64, 120
OFFSET_LIMIT = 180
ROOM_MIN, ROOM_MAX = -40.0, 60.0
NO_CAPS = "Open the dongle once while it is online"
NEEDS_FIRMWARE = "needs dongle firmware 2.6.0"


class Bad(Exception):
    """The rule is refused; the text is for the person."""


def _keys(value, allowed, what):
    if not isinstance(value, dict):
        raise Bad(f"{what}: not an object")
    unknown = sorted(set(value) - set(allowed))
    if unknown:
        raise Bad(f"{what}: unknown key {unknown[0][:32]}")
    return value


def _text(value, limit, what):
    if not isinstance(value, str) or not value.strip() or len(value.strip()) > limit or not value.strip().isprintable():
        raise Bad(f"{what}: 1 to {limit} printable characters")
    return value.strip()


def _number(value, low, high, what):
    if type(value) not in (int, float) or not math.isfinite(value) or not low <= value <= high:
        raise Bad(f"{what}: a number from {low:g} to {high:g}")
    return value


def _days(value):
    if (not isinstance(value, list) or not value or not all(type(d) is int and 0 <= d <= 6 for d in value)
            or len(set(value)) != len(value)):
        raise Bad("days: at least one of 0 (Sunday) to 6, each once")
    return sorted(value)


def _clock(value, what):
    if timing.parse_clock(value) is None:
        raise Bad(f"{what}: a time as HH:MM")
    return value


def check_trigger(value):
    if not isinstance(value, dict) or value.get("type") not in TRIGGERS:
        raise Bad("trigger: time, sun, room, clean or filter")
    kind = value["type"]
    if kind == "time":
        _keys(value, ("type", "at", "days"), "trigger")
        return {"type": kind, "at": _clock(value.get("at"), "at"), "days": _days(value.get("days"))}
    if kind == "sun":
        _keys(value, ("type", "event", "offset_min", "days"), "trigger")
        if value.get("event") not in ("rise", "set"):
            raise Bad("event: rise or set")
        offset = value.get("offset_min", 0)
        if type(offset) is not int or not -OFFSET_LIMIT <= offset <= OFFSET_LIMIT:
            raise Bad("offset: -180 to 180 minutes")
        return {"type": kind, "event": value["event"], "offset_min": offset, "days": _days(value.get("days"))}
    if kind == "room":
        _keys(value, ("type", "op", "value", "days"), "trigger")
        if value.get("op") not in ("above", "below"):
            raise Bad("op: above or below")
        degrees = round(float(_number(value.get("value"), ROOM_MIN, ROOM_MAX, "room temperature")), 1)
        return {"type": kind, "op": value["op"], "value": degrees,
                "days": _days(value.get("days", list(range(7))))}
    if kind == "clean":
        _keys(value, ("type", "event"), "trigger")
        if value.get("event") not in ("started", "finished"):
            raise Bad("event: started or finished")
        return {"type": kind, "event": value["event"]}
    _keys(value, ("type",), "trigger")
    return {"type": kind}


def check_only_if(value):
    value = _keys(value or {}, ("power", "from", "to"), "only if")
    power, start, end = value.get("power"), value.get("from"), value.get("to")
    if power not in (None, "on", "off"):
        raise Bad("only if power: on or off")
    if (start is None) != (end is None):
        raise Bad("only if: give both times of the window or neither")
    if start is not None:
        _clock(start, "from")
        _clock(end, "to")
        if start == end:
            raise Bad("only if: the window is empty")
    return {"power": power, "from": start, "to": end}


def check_notify(value):
    value = _keys(value or {"on": False}, ("on", "channels", "text"), "notify")
    if type(value.get("on")) is not bool:
        raise Bad("notify: on is true or false")
    out = {"on": value["on"]}
    channels = value.get("channels")
    if channels is not None:
        if not isinstance(channels, list) or not all(c in CHANNELS for c in channels) \
                or len(set(channels)) != len(channels):
            raise Bad("notify channels: web, push, mail")
        if value["on"] and not channels:
            raise Bad("notify channels: pick at least one")
        out["channels"] = channels
    text = value.get("text")
    if text not in (None, ""):
        out["text"] = _text(text, TEXT_LENGTH, "notify text")
    return out


def check_actions(value):
    """The shape of the actions, without a dongle's capabilities. A mode "off" is power off."""
    value = dict(_keys(value or {}, FIELDS, "actions"))
    if value.get("mode") == "off":
        if value.get("power") is True:
            raise Bad("actions: mode off and power on exclude each other")
        del value["mode"]
        value["power"] = False
    for key, item in value.items():
        if key in ("power", "self_clean"):
            if type(item) is not bool:
                raise Bad(f"{key}: true or false")
        elif key == "target":
            value[key] = round(float(_number(item, -20, 100, "set temperature")), 2)
        elif key in FLAGS:
            if type(item) not in (bool, int, str):
                raise Bad(f"{key}: a value the unit takes")
        elif not isinstance(item, str):
            raise Bad(f"{key}: a name the unit takes")
    if value.get("self_clean") is False:
        raise Bad("self_clean: a rule can only start one")
    if value.get("power") is False and "mode" in value:
        raise Bad("actions: a mode would switch the unit on again")
    if value.get("self_clean") and value.get("power") is False:
        raise Bad("actions: a self clean switches the unit off itself and then puts it back as it was; "
                  "leave the power as it is")
    if value.get("self_clean") and (value.get("power") is True or "mode" in value):
        raise Bad("actions: a self clean leaves the unit off")
    return {key: value[key] for key in FIELDS if key in value}


def check_rule(value):
    """A whole rule as the pages send it: the normalized form, or Bad."""
    value = _keys(value, ("name", "enabled", "trigger", "only_if", "actions", "notify"), "rule")
    if type(value.get("enabled", True)) is not bool:
        raise Bad("enabled: true or false")
    rule = {"name": _text(value.get("name"), NAME_LENGTH, "name"), "enabled": value.get("enabled", True),
            "trigger": check_trigger(value.get("trigger")), "only_if": check_only_if(value.get("only_if")),
            "actions": check_actions(value.get("actions")), "notify": check_notify(value.get("notify"))}
    if not rule["actions"] and not rule["notify"]["on"]:
        raise Bad("the rule does nothing: choose a setting or a notice")
    return rule


# ---------------------------------------------------------------- capabilities

def _extra(caps, key):
    for item in caps.get("extras") or []:
        if isinstance(item, dict) and item.get("key") == key and item.get("writable") is True:
            return item
    return None


def _names(caps, key):
    value = caps.get(key)
    return [v for v in value if isinstance(v, str)] if isinstance(value, list) else []


def clean_way(caps):
    """How a self clean is started: "extra" (AUX, the clean extra), "command" (clean_start), "firmware" (a Midea or
    Haier dongle on older firmware) or None (the unit has no command)."""
    if not caps:
        return None
    if _extra(caps, "clean"):
        return "extra"
    if caps.get("clean_command") is True:
        return "command"
    if caps.get("protocol") in ("Midea", "Haier") and caps.get("self_clean") is True and "clean_command" not in caps:
        return "firmware"
    return None


def snapshot(state, caps):
    """What a self clean is to put back: the settings of this state that the dongle can be given, as {field: value}.
    An off unit: power alone. None where the state does not say whether the unit is on."""
    mode = state.get("mode")
    if not isinstance(mode, str):
        return None
    if mode == "off":
        return {"power": False}
    found = {"power": True, "mode": mode, "fan": state.get("fan"), "swing": state.get("swing")}
    if type(state.get("target")) in (int, float):
        found["target"] = state["target"]
    extras = state.get("extras") if isinstance(state.get("extras"), dict) else {}
    for item in caps.get("extras") or []:
        key = item.get("key") if isinstance(item, dict) else None
        # "power" is the setting above (Haier lists it as an extra too); "clean" starts a clean.
        if (key in extras and key not in (*found, "target", "clean", "clean_start")
                and item.get("available") is not False):
            value = extras[key]
            if item.get("kind", item.get("type")) == "choice" and type(value) is int:
                value = str(value)          # a choice is read as a number and set by its listed text
            found[key] = value
    return {field: value for field, value in found.items()
            if field_problem(field, value, caps, mode) is None and len(_encoded(value)) <= VALUE_LENGTH}


def temperature_range(caps, mode=None):
    """(low, high) of the set point in a mode, or None where that mode takes none."""
    target = caps.get("target")
    if not isinstance(target, dict):
        return None
    if mode is not None and (mode == "fan_only" or mode in (target.get("fixed_modes") or [])):
        return None
    ranges = target.get("modes") if isinstance(target.get("modes"), dict) else {}
    pair = ranges.get(mode) if mode is not None else None
    if not (isinstance(pair, list) and len(pair) == 2):
        pair = [target.get("min"), target.get("max")]
    return tuple(pair) if all(type(v) in (int, float) for v in pair) else None


def field_problem(field, value, caps, mode=None):
    """Why this dongle cannot be given the setting, or None. `mode` is the mode it will be in, where known."""
    if not caps:
        return NO_CAPS
    if field == "power":
        return None
    if field == "mode":
        return None if value in _names(caps, "modes") and value != "off" else f"the unit has no mode {value}"
    if field in ("fan", "swing"):
        return None if value in _names(caps, field + "_modes") else f"the unit has no {field} {value}"
    if field == "target":
        span = temperature_range(caps, mode)
        if span is None:
            return "the unit takes no set temperature in this mode"
        return None if span[0] <= value <= span[1] else f"set temperature outside {span[0]:g}..{span[1]:g}"
    if field == "self_clean":
        way = clean_way(caps)
        if way in ("extra", "command"):
            return None
        return NEEDS_FIRMWARE if way == "firmware" else "the unit has no self clean command"
    item = _extra(caps, field)
    if item is None:
        return f"the unit has no {field} setting"
    kind = item.get("kind", item.get("type"))
    if kind == "bool":
        good = type(value) is bool
    elif kind == "choice":
        good = isinstance(value, str) and value in (item.get("options") or [])
    else:
        good = type(value) is int and item.get("min", value) <= value <= item.get("max", value)
    return None if good else f"the unit does not take that value for {field}"


def check_fits(actions, caps):
    """For saving: every action fits the dongle, or Bad with the first reason."""
    for field, value in actions.items():
        problem = field_problem(field, value, caps, actions.get("mode"))
        if problem:
            raise Bad(problem)
        if len(_encoded(value)) > VALUE_LENGTH:
            raise Bad(f"{field}: the value is too long")


def _encoded(value):
    return '"%s"' % value if isinstance(value, str) else str(value)


def offers(caps):
    """What the editor may offer for this dongle."""
    if not caps:
        return {"caps": False, "note": NO_CAPS}
    way = clean_way(caps)
    target = caps.get("target") if isinstance(caps.get("target"), dict) else None
    return {"caps": True, "protocol": caps.get("protocol"),
            "modes": [m for m in _names(caps, "modes") if m != "off"],
            "fan": _names(caps, "fan_modes"), "swing": _names(caps, "swing_modes"), "target": target,
            "flags": [dict({"key": k}, **{n: _extra(caps, k)[n] for n in ("type", "kind", "options", "min", "max")
                                          if n in _extra(caps, k)}) for k in FLAGS if _extra(caps, k)],
            "self_clean": way in ("extra", "command"),
            "self_clean_note": NEEDS_FIRMWARE if way == "firmware" else ""}


def overlapping_rooms(rules):
    """Pairs of names of enabled room rules with opposite power or mode actions whose bands overlap: a "below" rule
    whose level is above the level of an "above" rule."""
    rooms = [r for r in rules if r["enabled"] and r["trigger"]["type"] == "room"]
    found = []
    for low in (r for r in rooms if r["trigger"]["op"] == "below"):
        for high in (r for r in rooms if r["trigger"]["op"] == "above"):
            a, b = low["actions"], high["actions"]
            opposite = (("power" in a and "power" in b and a["power"] != b["power"])
                        or (a.get("power") is False and "mode" in b) or (b.get("power") is False and "mode" in a)
                        or ("mode" in a and "mode" in b and a["mode"] != b["mode"]))
            if opposite and low["trigger"]["value"] > high["trigger"]["value"]:
                found.append((low["name"], high["name"]))
    return found
