# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# PlatformIO pre-build script of the AmebaZ2 environment: the build fails if a source it compiles names a call that
# erases, writes or switches flash other than the two that are bounded: src/hal/ambz2/store_inl.h, whose erase() and
# write() are limited to the settings sectors, and src/hal/ambz2/boot_flash.c, whose only caller, boot_guard.cpp, limits
# them to the guard's sectors, the image slot that is not running and the type byte of the running one. ESP.flashEraseSector()
# also compiles on this chip, but passes a sector number where a byte offset is expected.
import os
import re
import sys

FORBIDDEN = re.compile(
    r"\b(flashEraseSector|flashEraseBlock|flashWrite|flash_erase_chip|partitionEraseRange|partitionWrite|flash_erase_\w+|"
    r"flash_write_word|flash_stream_write|flash_burst_write|lt_flash_erase\w*|lt_flash_write|fal_partition_erase\w*|"
    r"fal_partition_write|hal_flash_\w+|fdb_\w+|lt_ota_\w+|sys_clear_ota_signature|sys_recover_ota_signature|Preferences|EEPROM|Update)\b")
STORE = "hal/ambz2/store_inl.h"
# The calls each file may make.
ALLOWED = {STORE: {"lt_flash_erase_block", "lt_flash_write"},
           "hal/ambz2/boot_flash.c": {"flash_erase_sector", "flash_stream_write"},
           "hal/ambz2/boot_guard.cpp": {"lt_ota_dual_get_current"}}
# What this environment does not compile (platformio.ini, build_src_filter).
SKIPPED = ("hal/esp8266/", "transition/", "vault.cpp", "vault.h", "flashwide.h")


def code(text):
    """text without comments and string literals."""
    return re.sub(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"', " ", text, flags=re.S)


def check(source_dir):
    found = []
    if not os.path.isfile(os.path.join(source_dir, STORE)):
        return ["%s: no settings store, this is not the source directory" % source_dir]
    for root, _, files in os.walk(source_dir):
        for name in sorted(files):
            path = os.path.join(root, name)
            rel = os.path.relpath(path, source_dir).replace(os.sep, "/")
            if not name.endswith((".c", ".cpp", ".h")) or rel.startswith(SKIPPED):
                continue
            with open(path, encoding="utf-8") as source:
                for match in FORBIDDEN.finditer(code(source.read())):
                    if match.group(1) not in ALLOWED.get(rel, ()):
                        found.append("%s: %s" % (rel, match.group(1)))
    return found


def main(source_dir):
    found = check(source_dir)
    if found:
        sys.stderr.write("flash guard: not allowed in this build:\n  " + "\n  ".join(found) + "\n")
        return 1
    print("flash guard: no flash call outside the settings store and the boot guard")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1]))
else:
    Import("env")  # noqa: F821  (provided by PlatformIO)
    if main(env.subst("$PROJECT_SRC_DIR")):  # noqa: F821
        env.Exit(1)  # noqa: F821
