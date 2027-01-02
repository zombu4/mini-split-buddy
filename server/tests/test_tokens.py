# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The theme values: the style sheet matches the token file, listed pairs are readable, brand values unchanged."""
import unittest

from tests import SERVER
import build_tokens


def channels(colour):
    return [int(colour[i:i + 2], 16) / 255 for i in (1, 3, 5)]


def luminance(rgb):
    """Relative luminance as WCAG 2 defines it."""
    linear = [c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4 for c in rgb]
    return 0.2126 * linear[0] + 0.7152 * linear[1] + 0.0722 * linear[2]


def ratio(a, b):
    high, low = sorted((luminance(a), luminance(b)), reverse=True)
    return (high + 0.05) / (low + 0.05)


class Tokens(unittest.TestCase):
    def setUp(self):
        self.tokens = build_tokens.load()

    def background(self, spec, mode):
        """A named colour, or a tint composited over its background with the pill's alpha."""
        colours = self.tokens["color"]
        if isinstance(spec, str):
            return channels(colours[spec][mode])
        alpha = self.tokens["pill"]["tintAlpha"]
        top, under = channels(colours[spec["tint"]][mode]), channels(colours[spec["over"]][mode])
        return [alpha * t + (1 - alpha) * u for t, u in zip(top, under)]

    def test_css_matches_json(self):
        css = (SERVER / "web" / "tokens.css").read_text(encoding="utf-8")
        self.assertEqual(build_tokens.render(self.tokens), css)

    def test_pairs_pass_in_light_and_dark(self):
        minimum = self.tokens["contrast"]["minimum"]
        for mode in ("light", "dark"):
            for text, under in self.tokens["contrast"]["pairs"]:
                with self.subTest(mode=mode, text=text, background=under):
                    value = ratio(channels(self.tokens["color"][text][mode]), self.background(under, mode))
                    self.assertGreaterEqual(value, minimum)

    def test_brand_values(self):
        colours = self.tokens["color"]
        self.assertEqual(colours["deep"], {"light": "#0A2B33", "dark": "#0A2B33"})
        self.assertEqual(colours["coralFill"], {"light": "#B5482B", "dark": "#EE8460"})
        self.assertEqual(colours["canvas"], {"light": "#F6F1E9", "dark": "#0B1316"})


if __name__ == "__main__":
    unittest.main()
