# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# PlatformIO pre-build script: defines BUILD_ID as the git short hash of the source tree, with "-dirty" added when
# the tree has changes that are not committed. Without a git checkout nothing is defined, and src/apiv1.cpp uses the
# compile date and time instead.
# Launch type "pre:": https://docs.piolabs.com/reference/scripting-api/launch-types
# env.Append(CPPDEFINES=...) with env.StringifyMacro(): https://docs.piolabs.com/reference/platformio-ini/env/build-flags
import os
import subprocess

Import("env")  # noqa: F821  (provided by PlatformIO)

PROJECT = env.subst("$PROJECT_DIR")  # noqa: F821


def git(*args):
    return subprocess.check_output(("git",) + args, cwd=PROJECT, stderr=subprocess.DEVNULL).decode().strip()


# Only this project's own checkout counts, not a repository it may have been unpacked into.
if os.path.exists(os.path.join(PROJECT, ".git")):
    try:
        build_id = git("rev-parse", "--short", "HEAD")
        if git("status", "--porcelain"):
            build_id += "-dirty"
        env.Append(CPPDEFINES=[("BUILD_ID", env.StringifyMacro(build_id))])  # noqa: F821
        print("build id: " + build_id)
    except (OSError, subprocess.CalledProcessError) as error:
        print("build id: git failed (%s), using the compile date" % error)
