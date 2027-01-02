# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# PlatformIO pre-build script of the signed builds (env esp8266_4m and those that extend it): a build without
# -DMSB_TEST_KEYS needs src/cloud_server.h, the public cloud server, which tools/set_cloud_server.py writes.
import os
import sys

MISSING = ("src/cloud_server.h is missing: run tools/set_cloud_server.py '<connection line>' with the line the server's "
           "installer printed, or build one of the *_testkeys envs")


def check(repo, defines):
    """The errors of a build of the repository at repo with these preprocessor definitions."""
    names = {d[0] if isinstance(d, (tuple, list)) else d for d in defines}
    if "MSB_TEST_KEYS" in names or os.path.isfile(os.path.join(repo, "src", "cloud_server.h")):
        return []
    return [MISSING]


if "Import" in globals():  # run by PlatformIO; the host tests import it
    Import("env")  # noqa: F821  (provided by PlatformIO)
    defines = env.ParseFlags(env.get("BUILD_FLAGS", [])).get("CPPDEFINES", [])  # noqa: F821
    errors = check(env.subst("$PROJECT_DIR"), defines)  # noqa: F821
    for line in errors:
        sys.stderr.write("cloud server: " + line + "\n")
    if errors:
        env.Exit(1)  # noqa: F821
