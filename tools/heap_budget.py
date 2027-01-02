# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# heap_budget.py - after the link of the signed 4 MB build: every update path (online check, online install, upload over
# the web page, ArduinoOTA) has to leave SPARE bytes of the main heap free at its worst bound, counting what an update
# releases before it writes, and the second heap has to hold a connection with an install's buffers
# (src/hal/esp8266/tls_budget.h), with the firmware that was built. Static RAM takes from the main heap, code in IRAM
# from the second heap. The build fails when either no longer fits.
# The cloud link (design 8.5) gives all its heap back before an update, so it adds only static RAM to those paths. It
# has its own two gates (the second heap beside the frame log while it connects, the main heap while it is held), and
# the build also has to hold the wrap of Update.begin() and keep the link's and the gzip walk's tables in flash.
import os
import re
import subprocess

Import("env")  # noqa: F821 (PlatformIO)

IRAM_START, IRAM_SIZE = 0x40100000, 0xC000
FLASH_START = 0x40200000
# Each has to be a symbol of the image that lies in flash.
IN_FLASH = ("GZ_CRC", "GZ_LENGTH", "GZ_DISTANCE", "CLOUD_PUBLIC_NAME", "CLOUD_PUBLIC_KEY", "CLOUD_PUBLIC_SPARE")


def constants(*paths):
    values = {}
    for path in paths:
        with open(path) as header:
            for name, sum_ in re.findall(r"^const uint32_t (\w+) = ([\w +]+);", header.read(), re.M):
                values[name] = sum(values[t] if t in values else int(t) for t in (p.strip() for p in sum_.split("+")))
    return values


def core_stack(env):
    """Bytes of the second stack BearSSL runs on, as the core that is built with defines it."""
    core = env.PioPlatform().get_package_dir("framework-arduinoespressif8266")
    with open(os.path.join(core, "cores", "esp8266", "StackThunk.cpp")) as source:
        return int(re.search(r"^#define _stackSize \((\d+)/4\)", source.read(), re.M).group(1))


def check(source, target, env):
    src = os.path.join(env.subst("$PROJECT_DIR"), "src")
    b = constants(os.path.join(src, "online_sizes.h"), os.path.join(src, "hal", "esp8266", "tls_budget.h"))
    if core_stack(env) != b["THUNK"]:
        raise SystemExit("heap budget: the core's BearSSL stack is %d bytes, tls_budget.h counts %d" %
                         (core_stack(env), b["THUNK"]))
    elf = str(target[0])
    size = env.subst("$SIZETOOL")
    nm = size[: -len("size")] + "nm"
    path = env["ENV"]["PATH"]
    run = lambda *c: subprocess.check_output(c, env=dict(os.environ, PATH=path), text=True)
    sections = dict((w[0], int(w[1])) for w in (l.split() for l in run(size, "-A", elf).splitlines())
                    if len(w) > 2 and w[1].isdigit())
    static = sections[".data"] + sections[".rodata"] + sections[".bss"]
    symbols = run(nm, elf).splitlines()
    text_end = next(int(l.split()[0], 16) for l in symbols if l.endswith(" _text_end"))
    # The TLS stack: without the wrap (platformio.ini) the handshake runs BearSSL's m15 code and its larger frames.
    for name in ("__wrap_br_ssl_engine_set_default_ecdsa", "low_muladd"):
        if not any(l.endswith(" " + name) for l in symbols):
            raise SystemExit("heap budget: %s is not in the firmware (src/hal/esp8266/p256_verify.c, tls.cpp)" % name)
    wrap = "__wrap__ZN12UpdaterClass5beginEjiih"
    if not any(l.endswith(" " + wrap) for l in symbols):
        raise SystemExit("heap budget: %s is not in the firmware (src/main.cpp, platformio.ini)" % wrap)
    for name in IN_FLASH:
        # A name may be mangled: the plain name stands in it, after its length.
        found = [int(w[0], 16) for w in (l.split() for l in symbols)
                 if len(w) == 3 and re.search(r"(^|[0-9])%s(E|$)" % name, w[2])]
        if not found or min(found) < FLASH_START:
            raise SystemExit("heap budget: %s is not in the firmware's flash" % name)
    idle = b["MEASURED_FREE"] - (static - b["MEASURED_STATIC"]) - b["MODULE_HEAP"]
    second = IRAM_SIZE - (text_end - IRAM_START) - 32
    left = second - b["JOB_BUFFERS"]
    print("heap budget: main heap %d free with the TLS stack held (static RAM %d)" % (idle, static))
    short = []
    # Every main heap gate also holds against the lower reading of the same build (tls_budget.h, MEASURED_FREE_LOW).
    drop = b["MEASURED_FREE"] - b["MEASURED_FREE_LOW"]
    for label, key, released in (("online check", "CHECK_HELD", 0), ("online install", "INSTALL_HELD", b["RELEASED"]),
                                 ("web upload", "UPLOAD_HELD", b["RELEASED"]), ("ArduinoOTA", "OTA_HELD", b["RELEASED"])):
        remain = idle + released - b[key]
        print("heap budget: %s takes at most %d, releases %d, %d left (%d at the lower reading), %d wanted" %
              (label, b[key], released, remain, remain - drop, b["SPARE"]))
        if remain - drop < b["SPARE"]:
            short.append(label)
    # An online check that keeps event streams (tls_budget.h, streamsFit). One has to be possible on a dongle at the
    # reading, or the rule never keeps any there; two are printed with what they are short and do not fail the build.
    # The reading was taken without a bridge client, so nothing is credited for one.
    for streams, label in ((1, "one event stream"), (2, "both event streams")):
        kept = b["CHECK_HELD"] + streams * b["STREAM_HELD"]
        remain = idle - kept
        low = remain - drop
        print("heap budget: online check with %s kept takes at most %d, %d left (%d at the lower reading), %d wanted%s" %
              (label, kept, remain, low, b["SPARE"], "" if low >= b["SPARE"] else ", %d short" % (b["SPARE"] - low)))
        if streams == 1 and low < b["SPARE"]:
            short.append("an online check that keeps an event stream")
    print("heap budget: second heap %d, %d with an install's buffers, %d needed, %d over" %
          (second, left, b["IRAM_NEED"], left - b["IRAM_NEED"]))
    if left < b["IRAM_NEED"]:
        short.append("the second heap")
    left = second - b["CHECK_IRAM"]
    print("heap budget: second heap %d with the frame log and a check's buffer, %d needed, %d over" %
          (left, b["IRAM_NEED"], left - b["IRAM_NEED"]))
    if left < b["IRAM_NEED"]:
        short.append("the second heap beside the frame log")
    # The cloud link: opening it beside the frame log, and holding it at both readings.
    need = b["CLOUD_HELD_IRAM"]
    left = second - b["LOG_BLOCK"]
    print("heap budget: second heap %d with the frame log, %d needed to open the cloud link, %d over" %
          (left, need, left - need))
    if left < need:
        short.append("the cloud link's connection in the second heap")
    remain = idle - b["CLOUD_HELD_DRAM"]
    print("heap budget: the cloud link holds %d, %d left (%d at the lower reading), %d wanted" %
          (b["CLOUD_HELD_DRAM"], remain, remain - drop, b["SPARE"]))
    if remain - drop < b["SPARE"]:
        short.append("the held cloud link")
    if short:
        raise SystemExit("heap budget: no room left for %s, against the readings of %d and %d bytes free with %d of static "
                         "RAM; "
                         "if a dongle now has more free, enter a new pair of readings (src/hal/esp8266/tls_budget.h)" %
                         (", ".join(short), b["MEASURED_FREE"], b["MEASURED_FREE_LOW"], b["MEASURED_STATIC"]))


env.AddPostAction("$BUILD_DIR/${PROGNAME}.elf", check)
