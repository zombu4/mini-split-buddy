# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""What a rule may hold, and what each kind of dongle may be given."""
import unittest

from tests import SERVER  # noqa: F401  (puts msbweb on the path)
from tests.autohelper import caps
from msbweb import autorules

TIME = {"type": "time", "at": "07:00", "days": [1, 2]}


def rule(**more):
    return {"name": "n", "trigger": TIME, "actions": {"power": False}, **more}


class Rules(unittest.TestCase):
    def test_a_whole_rule_is_normalized(self):
        made = autorules.check_rule(rule(name=" night ", actions={"mode": "off"}))
        self.assertEqual((made["name"], made["actions"], made["enabled"]), ("night", {"power": False}, True))
        self.assertEqual(made["only_if"], {"power": None, "from": None, "to": None})
        self.assertEqual(made["notify"], {"on": False})

    def test_what_is_refused(self):
        bad = [rule(extra=1), rule(name=""), rule(name="x" * 65), rule(name="a\nb"), rule(actions={}),
               rule(actions={"power": 1}), rule(actions={"colour": "red"}), rule(actions={"self_clean": False}),
               rule(actions={"power": False, "mode": "cool"}), rule(actions={"self_clean": True, "mode": "cool"}),
               rule(actions={"target": float("nan")}), rule(trigger={"type": "weather"}),
               rule(trigger={**TIME, "at": "25:00"}), rule(trigger={**TIME, "days": []}),
               rule(trigger={**TIME, "days": [7]}), rule(trigger={**TIME, "more": 1}),
               rule(trigger={"type": "sun", "event": "set", "offset_min": 181, "days": [0]}),
               rule(trigger={"type": "room", "op": "below", "value": 99}),
               rule(only_if={"from": "07:00"}), rule(only_if={"from": "07:00", "to": "07:00"}),
               rule(only_if={"power": "maybe"}), rule(notify={"on": True, "text": "x" * 121}),
               rule(notify={"on": True, "text": "a\x07"}), rule(notify={"on": True, "channels": ["sms"]}),
               rule(notify={"on": True, "channels": []})]
        for value in bad:
            with self.subTest(value=value):
                with self.assertRaises(autorules.Bad):
                    autorules.check_rule(value)

    def test_every_trigger(self):
        for trigger in ({"type": "sun", "event": "rise", "offset_min": -180, "days": [0]},
                        {"type": "room", "op": "above", "value": 25.55},
                        {"type": "clean", "event": "started"}, {"type": "filter"}):
            with self.subTest(trigger=trigger):
                self.assertEqual(autorules.check_rule(rule(trigger=trigger))["trigger"]["type"], trigger["type"])


class Capabilities(unittest.TestCase):
    def test_the_way_to_start_a_clean(self):
        ways = [(caps(), "extra"), (caps("Haier", clean_extra=False, clean_command=True), "command"),
                (caps("Midea", clean_extra=False, clean_command=True), "command"),
                (caps("Midea", clean_extra=False), "firmware"), (caps("Haier", clean_extra=False), "firmware"),
                (caps("TCL", clean_extra=False), None), (caps("Midea", clean_extra=False, clean_command=False), None),
                (None, None)]
        for document, way in ways:
            with self.subTest(way=way, protocol=document and document["protocol"]):
                self.assertEqual(autorules.clean_way(document), way)

    def test_what_fits(self):
        document = caps()
        for field, value in (("power", True), ("mode", "heat"), ("fan", "low"), ("swing", "vertical"),
                             ("target", 16), ("turbo", True), ("self_clean", True)):
            with self.subTest(field=field):
                self.assertIsNone(autorules.field_problem(field, value, document, "cool"))
        for field, value, mode in (("mode", "turbo", None), ("fan", "max", None), ("target", 33, "cool"),
                                   ("target", 20, "fan_only"), ("turbo", "yes", None), ("sleep", True, None)):
            with self.subTest(field=field, value=value):
                self.assertIsNotNone(autorules.field_problem(field, value, document, mode))
        self.assertEqual(autorules.field_problem("power", True, None), autorules.NO_CAPS)

    def test_what_the_editor_is_offered(self):
        self.assertEqual(autorules.offers(None), {"caps": False, "note": autorules.NO_CAPS})
        offered = autorules.offers(caps())
        self.assertNotIn("off", offered["modes"])
        self.assertEqual([f["key"] for f in offered["flags"]], ["eco", "turbo"])
        self.assertTrue(offered["self_clean"])
        self.assertEqual(autorules.offers(caps("Midea", clean_extra=False))["self_clean_note"],
                         autorules.NEEDS_FIRMWARE)

    def test_overlapping_room_bands(self):
        def room(name, op, value, actions):
            return {"name": name, "enabled": True, "actions": actions,
                    "trigger": {"type": "room", "op": op, "value": value}}

        heat, cool = room("heat", "below", 24, {"mode": "heat"}), room("cool", "above", 22, {"mode": "cool"})
        self.assertEqual(autorules.overlapping_rooms([heat, cool]), [("heat", "cool")])
        self.assertEqual(autorules.overlapping_rooms([room("h", "below", 19, {"mode": "heat"}), cool]), [])


if __name__ == "__main__":
    unittest.main()
