# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Notices: raised twice they stay one, cleared they go."""
import os
import stat
import tempfile
import unittest

import tests  # noqa: F401
from msbweb import notices


class Notices(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.path = os.path.join(self.folder.name, "notices.json")

    def tearDown(self):
        self.folder.cleanup()

    def test_raise_and_clear(self):
        self.assertEqual(notices.read(self.path), [])
        notices.raise_(self.path, "cert", "the certificate ends soon")
        first = notices.read(self.path)[0]["since"]
        notices.raise_(self.path, "cert", "the certificate ends in 3 days")
        notices.raise_(self.path, "ranges", "the proxy's ranges changed")
        items = notices.read(self.path)
        self.assertEqual([i["id"] for i in items], ["cert", "ranges"])
        self.assertEqual((items[0]["text"], items[0]["since"]), ("the certificate ends in 3 days", first))
        self.assertEqual(stat.S_IMODE(os.stat(self.path).st_mode), 0o640)
        notices.clear(self.path, "cert")
        notices.clear(self.path, "cert")
        self.assertEqual([i["id"] for i in notices.read(self.path)], ["ranges"])
        self.assertEqual(os.listdir(self.folder.name), ["notices.json"])


if __name__ == "__main__":
    unittest.main()
