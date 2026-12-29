# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# heap_budget.py - after the link of the signed 4 MB build: every update path (online check, online install, upload over
# the web page, ArduinoOTA) has to leave MARGIN bytes of the main heap free at its worst bound, and the second heap has to
# hold a connection with an install's buffers (src/hal/esp8266/tls_budget.h), with the firmware that was built. Static RAM
# takes from the main heap, code in IRAM from the second heap. The build fails when either no longer fits.
import os
import re
import subprocess

Import("env")  # noqa: F821 (PlatformIO)

IRAM_START, IRAM_SIZE = 0x40100000, 0xC000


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
    idle = b["MEASURED_FREE"] - (static - b["MEASURED_STATIC"])
    second = IRAM_SIZE - (text_end - IRAM_START) - 32
    left = second - b["JOB_BUFFERS"]
    print("heap budget: main heap %d free with the TLS stack held (static RAM %d)" % (idle, static))
    short = []
    for label, key in (("online check", "CHECK_HELD"), ("online install", "INSTALL_HELD"),
                       ("web upload", "UPLOAD_HELD"), ("ArduinoOTA", "OTA_HELD")):
        remain = idle - b[key]
        print("heap budget: %s takes at most %d, %d left, %d wanted" % (label, b[key], remain, b["MARGIN"]))
        if remain < b["MARGIN"]:
            short.append(label)
    print("heap budget: second heap %d, %d with an install's buffers, %d needed, %d over" %
          (second, left, b["IRAM_NEED"], left - b["IRAM_NEED"]))
    if left < b["IRAM_NEED"]:
        short.append("the second heap")
    if short:
        raise SystemExit("heap budget: no room left for %s, against the reading of %d bytes free with %d of static RAM; "
                         "if a dongle now has more free, enter a new pair of readings (src/hal/esp8266/tls_budget.h)" %
                         (", ".join(short), b["MEASURED_FREE"], b["MEASURED_STATIC"]))


env.AddPostAction("$BUILD_DIR/${PROGNAME}.elf", check)
