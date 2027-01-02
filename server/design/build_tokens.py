#!/usr/bin/env python3
# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Writes server/web/tokens.css from tokens.json, the only place a theme value is written.

Use: python3 -I server/design/build_tokens.py
"""
import json
import pathlib

HERE = pathlib.Path(__file__).resolve().parent
JSON_PATH = HERE / "tokens.json"
CSS_PATH = HERE.parent / "web" / "tokens.css"

HEADER = ("/* Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the "
          "Mini Split Buddy Firmware License 1.0 (see LICENSE). */\n"
          "/* Written by server/design/build_tokens.py from tokens.json. Do not edit by hand. */\n")

# Font family names that are CSS keywords and must not be quoted.
GENERIC = {"serif", "sans-serif", "monospace", "system-ui", "ui-monospace", "-apple-system"}


def load(path=JSON_PATH):
    return json.loads(pathlib.Path(path).read_text(encoding="utf-8"))


def _rgba(colour, alpha):
    """"#RRGGBB" with an alpha as a CSS colour."""
    r, g, b = (int(colour[i:i + 2], 16) for i in (1, 3, 5))
    return f"rgba({r},{g},{b},{alpha})"


def _stack(names):
    return ",".join(n if n in GENERIC else f'"{n}"' for n in names)


def _value(spec):
    """A colour given as the name of a colour token or as {"color", "alpha"}."""
    if isinstance(spec, str):
        return f"var(--msb-{spec})"
    return _rgba(spec["color"], spec["alpha"])


def _colours(tokens, mode):
    """The declarations that differ between light and dark."""
    out = [f"--msb-{name}:{pair[mode]};" for name, pair in tokens["color"].items()]
    button = tokens["button"]
    out.append(f"--msb-disabled-fill:{_value(button['disabledFill'][mode])};")
    out.append(f"--msb-disabled-ink:{_value(button['disabledInk'][mode])};")
    out.append(f"color-scheme:{mode};")
    return "".join(out)


def _measures(tokens):
    """Type, spacing and the component values: the same in light and dark."""
    t, card, button, tile = tokens["type"], tokens["card"], tokens["button"], tokens["tile"]
    pill, empty, error, section = tokens["pill"], tokens["empty"], tokens["error"], tokens["section"]
    shadow = _rgba(tokens["color"][card["shadowColor"]]["light"], card["shadowAlpha"])
    values = {
        "type-display": _stack(t["display"]["stack"]),
        "type-ui": _stack(t["ui"]["stack"]),
        "type-number": _stack(t["number"]["stack"]),
        "display-weight": t["display"]["weight"],
        "title3": f"{t['display']['title3']}px",
        "title2": f"{t['display']['title2']}px",
        "title": f"{t['display']['title']}px",
        "large-title": f"{t['display']['largeTitle']}px",
        "decorative": f"{t['display']['decorativeFrom']}px",
        "body": f"{t['ui']['body']}px",
        "subheadline": f"{t['ui']['subheadline']}px",
        "caption": f"{t['ui']['caption']}px",
        "button-weight": t["ui"]["buttonWeight"],
        "number-size": f"{t['number']['size']}px",
        "number-weight": t["number"]["weight"],
        "eyebrow-size": f"{t['eyebrow']['size']}px",
        "eyebrow-weight": t["eyebrow"]["weight"],
        "eyebrow-tracking": f"{t['eyebrow']['tracking']}em",
        "card-padding": f"{card['padding']}px",
        "card-radius": f"{card['radius']}px",
        "card-border": f"{card['border']}px solid var(--msb-{card['borderColor']})",
        "card-shadow": f"0 {card['shadowY']}px {card['shadowBlur']}px {shadow}",
        "button-height": f"{button['minHeight']}px",
        "button-radius": f"{button['radius']}px",
        "button-press": button["pressScale"],
        "button-press-time": f"{button['pressSeconds']}s",
        "tile-press": tile["pressScale"],
        "tile-press-time": f"{tile['pressSeconds']}s",
        "pill-tint": f"{round(pill['tintAlpha'] * 100)}%",
        "pill-pad": f"{pill['padY']}px {pill['padX']}px",
        "pill-gap": f"{pill['gap']}px",
        "pill-weight": pill["weight"],
        "section-title": f"{section['title']}px",
        "section-action-weight": section["actionWeight"],
        "empty-symbol": f"{empty['symbol']}px",
        "empty-circle": f"{empty['circle']}px",
        "empty-circle-tint": f"{round(empty['circleAlpha'] * 100)}%",
        "empty-title": f"{empty['title']}px",
        "empty-padding": f"{empty['padding']}px",
        "error-padding": f"{error['padding']}px",
        "wave-time": f"{tokens['wave']['seconds']}s",
    }
    return "".join(f"--msb-{name}:{value};" for name, value in values.items())


def render(tokens):
    """The whole style sheet: light by default, dark by the system or by choice, light by choice."""
    light, dark = _colours(tokens, "light"), _colours(tokens, "dark")
    return (HEADER
            + f":root{{{_measures(tokens)}{light}}}\n"
            + f"@media (prefers-color-scheme:dark){{:root:not([data-theme=\"light\"]){{{dark}}}}}\n"
            + f":root[data-theme=\"dark\"]{{{dark}}}\n"
            + f":root[data-theme=\"light\"]{{{light}}}\n")


if __name__ == "__main__":
    CSS_PATH.write_text(render(load()), encoding="utf-8")
