# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# rodata_flash.py - signed 4 MB build: the constants of the firmware's own sources go to flash instead of the main
# heap's RAM. After each of these objects is compiled, its string sections (.rodata*.str*) and, for the sources of
# TABLES, its other read-only sections are renamed to .irom0.text.*, which the core's linker script places in flash. A
# byte or half word read from flash is served by the core's non32xfer handler (core_esp8266_non32xfer.cpp), installed
# in this build for its IRAM heap before any constructor runs (core_esp8266_main.cpp, user_init).
# Nothing moved may be read from an interrupt, with the flash cache off or on the crash path, or be the source of a
# flash write; no source of the firmware has an interrupt handler of its own. Every source of the build is named in one
# of the three lists below, or the build stops: a new one is looked at first.
import os
import subprocess

Import("env")  # noqa: F821 (PlatformIO)

# Strings and tables.
TABLES = ("acaux.cpp", "api_core.cpp", "apiv1.cpp", "autoname.cpp", "boot.cpp", "bridge.cpp", "cleansched.cpp",
          "cloud.cpp", "cloud_enrol.cpp", "cloud_id.cpp", "cloudprefs.cpp", "cloudtls_engine.c", "main.cpp", "mqtt.cpp",
          "netmgr.cpp",
          "online.cpp", "onlineprefs.cpp", "protodetect.cpp", "settings.cpp",
          "signing.cpp", "tzrule.cpp", "web.cpp", "proto/haier_frame.cpp", "proto/midea_frame.cpp",
          "proto/proto_aux.cpp", "proto/proto_haier.cpp", "proto/proto_midea.cpp", "proto/proto_tcl.cpp",
          "proto/registry.cpp", "proto/tcl_frame.cpp", "hal/esp8266/acuart.cpp", "hal/esp8266/tls.cpp",
          "hal/esp8266/cloudtls.cpp",
          "hal/esp8266/verify.cpp")
# Strings only: these run while an update is written to flash, and their tables stay in RAM (the release keys). The
# gzip walk's tables of imagecheck.cpp are PROGMEM in the source itself.
STRINGS = ("hal/esp8266/imagecheck.cpp", "hal/esp8266/upload.cpp")
# Stay in RAM whole: diag.cpp and safemode.cpp run in the crash callback and the stall timer, where a trapped read
# would be an exception inside an exception; config.cpp and vault.cpp make the settings' flash writes; p256_verify.c is
# the TLS signature check's inner loop.
# Of a source that stays in RAM: the string sections of functions that only loop() calls, by the start of their names
# (the names of hal/esp8266/diag.cpp.o, size -A). A name that matches no section stops the build.
PARTS = {"hal/esp8266/diag.cpp": (".rodata._Z12diagPrevJsonv.str", ".rodata._Z12diagPrevTextv.str")}
KEPT = ("hal/esp8266/diag.cpp", "hal/esp8266/safemode.cpp", "config.cpp", "vault.cpp", "hal/esp8266/p256_verify.c")

def move(tables, parts=None):
    def action(source, target, env):
        obj = str(target[0])
        size = env.subst("$SIZETOOL")
        objcopy = env.subst("$OBJCOPY")
        run_env = dict(os.environ, PATH=env["ENV"]["PATH"])
        listing = subprocess.check_output([size, "-A", obj], env=run_env, text=True)
        args = []
        found = set()
        for words in (line.split() for line in listing.splitlines()):
            # Vtables (.rodata._ZTV*) are the linker script's own to place.
            if len(words) > 2 and words[0].startswith(".rodata") and not words[0].startswith(".rodata._ZTV"):
                if parts is not None:
                    named = [p for p in parts if words[0].startswith(p)]
                    if not named:
                        continue
                    found.update(named)
                if ".str" in words[0]:
                    args += ["--rename-section", "%s=.irom0.text.str%s" % (words[0], words[0][len(".rodata"):])]
                elif tables:
                    args += ["--rename-section", "%s=.irom0.text.tab%s" % (words[0], words[0][len(".rodata"):])]
        if parts is not None and found != set(parts):
            raise SystemExit("rodata_flash: %s has no section %s" % (obj, ", ".join(sorted(set(parts) - found))))
        if args:
            subprocess.check_call([objcopy] + args + [obj], env=run_env)
    return action


src = env.subst("$PROJECT_SRC_DIR")  # noqa: F821
for root, _, files in os.walk(src):
    for name in files:
        path = os.path.relpath(os.path.join(root, name), src).replace(os.sep, "/")
        if not name.endswith((".c", ".cpp", ".S")):
            continue
        if path not in TABLES + STRINGS + KEPT:
            raise SystemExit("rodata_flash: %s is in none of the lists of tools/rodata_flash.py" % path)

for name in TABLES:
    env.AddPostAction("$BUILD_DIR/src/%s.o" % name, move(True))  # noqa: F821
for name in STRINGS:
    env.AddPostAction("$BUILD_DIR/src/%s.o" % name, move(False))  # noqa: F821
for name, parts in PARTS.items():
    env.AddPostAction("$BUILD_DIR/src/%s.o" % name, move(False, parts))  # noqa: F821
