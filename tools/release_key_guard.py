# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# PlatformIO pre-build script of the signed builds (env esp8266_4m and those that extend it): a release or pre-release
# version is not built while src/release_key.h holds test keys. -DMSB_TEST_KEYS (the *_testkeys env) builds with the
# test keys; a test version (X.Y.Z-<name>, never published) is built with a warning.
import os
import sys


def check(repo, defines):
    """(warnings, errors) of a build of the repository at repo with these preprocessor definitions."""
    sys.path.insert(0, os.path.join(repo, "tools"))
    sys.dont_write_bytecode = True
    import relsign
    names = {d[0] if isinstance(d, (tuple, list)) else d: d[1] if isinstance(d, (tuple, list)) else None
             for d in defines}
    version = str(names.get("FW_VERSION", "")).strip('\\"')
    try:
        number = relsign.version_number(version)
        if "MSB_TEST_KEYS" in names:
            if (number & 0xFF) != 0:
                return [], ["a build with MSB_TEST_KEYS needs a test version (X.Y.Z-<name>), not " + version]
            return ["built with the TEST keys: not for release"], []
        keys = relsign.keys_of(os.path.join(repo, "src", "release_key.h"))
        if relsign.holds_test_key(keys, repo):
            why = ("src/release_key.h holds the test keys: run tools/make_release_keys.py, or build one of the "
                   "*_testkeys envs")
            if number & 0xFF:
                return [], [why]
            return [why + " (this test build holds them)"], []
    except (relsign.ReleaseError, OSError) as error:
        return [], [str(error)]
    return [], []


if "Import" in globals():  # run by PlatformIO; the host tests import it
    Import("env")  # noqa: F821  (provided by PlatformIO)
    defines = env.ParseFlags(env.get("BUILD_FLAGS", [])).get("CPPDEFINES", [])  # noqa: F821
    warnings, errors = check(env.subst("$PROJECT_DIR"), defines)  # noqa: F821
    for line in warnings:
        print("release keys: warning: " + line)
    for line in errors:
        sys.stderr.write("release keys: " + line + "\n")
    if errors:
        env.Exit(1)  # noqa: F821
