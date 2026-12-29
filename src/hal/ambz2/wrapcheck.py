# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# PlatformIO post-build script of the AmebaZ2 environment: the build fails unless the linked image holds the two wrappers
# for open networks (wifi.cpp) and the boot guard's lt_init_variant (boot_guard.cpp). Without the linker's --wrap
# (platformio.ini) nothing refers to the wrappers, and LibreTiny's lt_init_variant is a weak hook: in either case the
# link still succeeds without them, so their presence is what shows that they are there.
import subprocess
import sys

WRAPPERS = ("__wrap_wifi_connect", "__wrap_wifi_start_ap", "lt_init_variant")


def missing(nm_output):
    """The wrappers that are not defined in the text section of the image that nm_output lists."""
    defined = {fields[2] for fields in (line.split() for line in nm_output.splitlines())
               if len(fields) == 3 and fields[1] == "T"}
    return [name for name in WRAPPERS if name not in defined]


def check(target, source, env):
    nm = env.subst("$CC").replace("-gcc", "-nm")
    gone = missing(subprocess.check_output([nm, str(target[0])], env=env["ENV"], text=True))
    if gone:
        sys.stderr.write("wrap check: not linked in: %s\n" % ", ".join(gone))
        return 1
    print("wrap check: open networks go through wifi.cpp, the boot guard is linked")
    return 0


if "Import" in globals():  # run by PlatformIO
    Import("env")  # noqa: F821  (provided by PlatformIO)
    env.AddPostAction("$BUILD_DIR/${PROGNAME}.elf", check)  # noqa: F821
