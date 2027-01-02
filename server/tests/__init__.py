# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Server tests. Run from the server folder: python -m unittest tests.test_<name>."""
import pathlib
import sys

SERVER = pathlib.Path(__file__).resolve().parent.parent
# The web app, the setup programs and the token generator are imported from the tree, not from an installed copy.
for _folder in ("app", "setup", "design"):
    sys.path.insert(0, str(SERVER / _folder))
