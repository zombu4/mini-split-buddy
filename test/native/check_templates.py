# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# Render every template of the discovery payloads the host tests built (tpl_dump.h). Home Assistant and openHAB 5 use
# Python Jinja; openHAB 4 and older use Jinjava (openhab-addons 4.3.0,
# bundles/org.openhab.binding.mqtt.homeassistant), which parses neither a chained comparison nor dict.get().
# Usage: python3 check_templates.py DUMP
# With JINJAVA_CP set to the class path of jinjava and its dependencies, the same renders also run through Jinjava
# (JinjavaCheck.java, needs Java 11 or later).
import json
import os
import re
import subprocess
import sys

import jinja2

PATH = re.compile(r"value_json((?:\.\w+)+)")
# What a value of the state document may be, beside a key of the template's own dictionary.
VALUES = [0, 50, 200, "0", "7", "x", True, False, "cool", None]
MISSING = object()
# The unit codes are a list of numbers or null, and the key is absent without codes; what the template then reads.
CODES_PATH = ".climate.unit_codes"
CODES = [(None, "None"), ([], "none"), ([0], "0"), ([42, 49], "42, 49"), (MISSING, "None")]
# The values the firmware writes into fields that are always text (cleansched.cpp cleanResultName, cleanRestoreName).
TEXT_FIELDS = {
    ".self_clean_schedule.last_result": ["none", "start sent", "skipped: unit running"],
    ".self_clean_schedule.restore": ["none", "restored", "not restored: restart"],
}


def state(paths, value):
    root = {}
    for path in paths:
        node = root
        parts = path.strip(".").split(".")
        for part in parts[:-1]:
            node = node.setdefault(part, {})
        if value is not MISSING:
            node[parts[-1]] = value
    return root


def cases(payload):
    """(key, template, variables) of every template in a payload."""
    for key, text in payload.items():
        if not (key.endswith("_tpl") or key.endswith("_template")):
            continue
        if "value_json" in text:
            paths = PATH.findall(text)
            if paths and all(p in TEXT_FIELDS for p in paths):
                for i in range(3):
                    for j in range(3):
                        picked = {".self_clean_schedule.last_result": TEXT_FIELDS[".self_clean_schedule.last_result"][i],
                                  ".self_clean_schedule.restore": TEXT_FIELDS[".self_clean_schedule.restore"][j]}
                        root = {}
                        for path in paths:
                            root.setdefault("self_clean_schedule", {})[path.split(".")[-1]] = picked[path]
                        yield key, text, {"value_json": root}
                # A state document of a build without the restore field.
                yield key, text, {"value_json": {"self_clean_schedule": {"last_result": "none"}}}
                continue
            if paths and all(p == CODES_PATH for p in paths):
                for value, _ in CODES:
                    yield key, text, {"value_json": state(paths, value)}
                continue
            for value in VALUES + [MISSING]:
                yield key, text, {"value_json": state(paths, value)}
        elif "[value]" in text:  # a select's command: the entity's own options
            for option in payload["ops"]:
                yield key, text, {"value": option}
        else:
            yield key, text, {"value": "42"}


def main():
    env = jinja2.Environment()
    rendered = []
    failures = 0
    templates = set()
    with open(sys.argv[1], encoding="utf-8") as dump:
        lines = sorted(set(dump.read().splitlines()))
    for line in lines:
        topic, text = line.split("\t", 1)
        payload = json.loads(text)
        for key, template, variables in cases(payload):
            templates.add(template)
            # A number entity's field is a number or missing, never a boolean.
            if "/number/" in topic and key == "val_tpl":
                v = variables["value_json"]["climate"]["extras"]
                if isinstance(next(iter(v.values()), 0), bool):
                    continue
            try:
                out = env.from_string(template).render(**variables)
            except Exception as e:  # a template the engine refuses or cannot render
                # A reading that is not a number cannot be compared; the firmware sends numbers for number entities.
                if "/number/" in topic and isinstance(e, TypeError):
                    continue
                print("FAIL: %s %s: %s: %s" % (topic, key, template, e))
                failures += 1
                continue
            rendered.append({"topic": topic, "template": template, "vars": variables, "python": out})
            if CODES_PATH + " " in template:
                codes = variables["value_json"].get("climate", {}).get("unit_codes", MISSING)
                want = next(w for v, w in CODES if v is codes or v == codes)
                if out != want:
                    print("FAIL: %s: %r gave %r, not %r" % (topic, variables, out, want))
                    failures += 1
            if "/number/" in topic and key == "val_tpl":
                v = variables["value_json"]["climate"]["extras"]
                value = next(iter(v.values()), 0)
                low, high = payload["min"], payload["max"]
                if isinstance(value, int) and not isinstance(value, bool):
                    want = str(value) if low <= value <= high else "None"
                    if out != want:
                        print("FAIL: %s: %r gave %r" % (topic, value, out))
                        failures += 1
            if "/select/" in topic and key == "val_tpl" and "{% if v ==" in template:
                known = dict(re.findall(r"v == '([^']*)' %}([^{]*)\{", template))
                v = variables["value_json"].get("climate", {}).get("extras", {})
                want = known.get(str(next(iter(v.values()), None)), "None") if v else "None"
                if out != want:
                    print("FAIL: %s: %r gave %r, not %r" % (topic, v, out, want))
                    failures += 1
    # A temperature the unit does not report (null in the state document) reads "None" in Python Jinja; a reading of 0
    # stays 0. The Jinjava run below takes "" for that "None" (openHAB reads it as NULL) and else the same text.
    for name in ("room", "outdoor"):
        found = [t for t in templates if "value_json.climate.%s " % name in t]
        if not found:
            print("FAIL: no template for climate.%s in the dump" % name)
            failures += 1
        for t in found:
            for value, want in ((None, "None"), (0.0, "0.0"), (-5.0, "-5.0")):
                variables = {"value_json": {"climate": {name: value}}}
                out = env.from_string(t).render(**variables)
                if out != want:
                    print("FAIL: climate.%s %r gave %r, not %r" % (name, value, out, want))
                    failures += 1
                rendered.append({"topic": name, "template": t, "vars": variables, "python": out})
    if not templates:
        print("FAIL: no template in the dump")
        failures += 1
    print("templates (Python Jinja %s): %d templates, %d renders, %d failures"
          % (jinja2.__version__, len(templates), len(rendered), failures))
    classpath = os.environ.get("JINJAVA_CP")
    if classpath:
        java = os.path.join(os.path.dirname(os.path.abspath(__file__)), "JinjavaCheck.java")
        data = sys.argv[1] + ".cases.json"
        with open(data, "w", encoding="utf-8") as f:
            json.dump(rendered, f)
        failures += subprocess.run(["java", "-cp", classpath, java, data]).returncode != 0
    else:
        print("templates (Jinjava): not run, JINJAVA_CP is not set")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
