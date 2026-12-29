# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# PlatformIO post-build script: writes firmware.bin.gz next to firmware.bin after every build.
# The ESP8266 eboot bootloader inflates gzip-compressed images during the OTA copy.
# The gzip header carries an extra field (RFC 1952 section 2.3.1.1) with the length and CRC of the compressed data
# and the first 4 bytes of the image, which the firmware checks before it installs an upload; the layout is in
# src/imagecheck.h. The result is an ordinary gzip file.
# The script also checks that a later image of this size can still be installed over the network, and fails the build
# if not: the gzip file has to fit the update room of this build, and the raw image has to unpack below the stored
# upload (src/hal/esp8266/imagecheck.cpp). What a particular dongle has room for is shown by its own update page and checked by the
# firmware it runs, which refuses a file that does not fit.
import os
import re
import struct
import zlib

SECTOR = 0x1000
APP_START = 0x1000       # tools/sdk/include/spi_flash_geometry.h:11, APP_START_OFFSET
FLASH_BASE = 0x40200000  # where the flash appears in the address space (cores/esp8266/Esp.cpp:628)
UPLOAD_OVERHEAD = 1024   # allowance for the multipart boundary and part headers around the file in an upload
# Flash size codes in the high nibble of image header byte 3 (cores/esp8266/Esp.cpp magicFlashChipSize).
CODE_1M, CODE_4M = 2, 4
# The transition firmware (env transition) may not be larger than this, and the 4 MB build's gzip file has to pass
# the limits of a transition firmware of this size, which runs with eagle.flash.1m64.ld (_FS_start 0x402EB000).
TRANSITION_MAX = 0x60000
FS_START_1M = 0x402EB000
# Where the 4 MB layout's parts begin and end (ld/eagle.flash.4m.vault.ld): staging below _FS_start, settings copy B
# below _FS_end, the vault above it.
LAYOUT_4M = {"_FS_start": 0x40500000, "_FS_end": 0x405F0000, "_EEPROM_start": 0x405FB000}


def crc8266(data):
    """The CRC of the Arduino core's crc32() (cores/esp8266/crc32.cpp), as in the core's tools/elf2bin.py."""
    crc = 0xFFFFFFFF
    for byte in data:
        crc ^= byte << 24
        for _ in range(8):
            crc = ((crc << 1) ^ 0x04C11DB7 if crc & 0x80000000 else crc << 1) & 0xFFFFFFFF
    return crc


def pack(raw):
    """The gzip image of the raw firmware image."""
    if len(raw) < 4 or raw[0] != 0xE9:
        raise ValueError("not an ESP8266 image")
    # Updater cannot patch the flash mode inside a gzip image (Updater.cpp:416-417), so it has to be DOUT (3),
    # which platformio.ini sets with board_build.flash_mode.
    if raw[2] != 3:
        raise ValueError("flash mode byte is %d, not 3 (dout)" % raw[2])
    deflate = zlib.compressobj(9, zlib.DEFLATED, -15)
    body = deflate.compress(raw) + deflate.flush()
    body += struct.pack("<II", zlib.crc32(raw), len(raw))
    covered = bytes(raw[:4]) + body
    # ID1 ID2 CM=deflate FLG=FEXTRA MTIME=0 XFL=2 (best) OS=255 (unknown) XLEN SI1 SI2 LEN
    # "M4" for a 4 MB build: the regular 1 MB firmware refuses such a file (src/hal/esp8266/imagecheck.cpp).
    name = b"M4" if raw[3] >> 4 == CODE_4M else b"MS"
    head = struct.pack("<BBBBIBBH2sH", 0x1F, 0x8B, 8, 4, 0, 2, 255, 16, name, 12)
    return head + struct.pack("<II", len(body), crc8266(covered)) + covered


def sectors(n):
    """n rounded up to whole flash sectors."""
    return (n + SECTOR - 1) & ~(SECTOR - 1)


def sketch_size(raw):
    """ESP.getSketchSize() of the image firmware.bin (cores/esp8266/Esp.cpp:591-621): the end of the last segment
    of the application image behind the bootloader, rounded up to 16."""
    segments = raw[APP_START + 1]
    pos = APP_START + 8
    for _ in range(segments):
        pos += 8 + struct.unpack_from("<I", raw, pos + 4)[0]
    return (pos + 16) & ~15


def update_room(sketch, fs_start):
    """updateRoom() of src/web.cpp for a running sketch of this size: ESP.getFreeSketchSpace()
    (cores/esp8266/Esp.cpp:623-634) less one sector, in whole sectors."""
    free = (fs_start - FLASH_BASE) - sectors(sketch)
    return (free - SECTOR) & ~(SECTOR - 1)


def unpack_limit(gz_len, room, fs_start):
    """The largest raw image imagecheck takes from an upload of this gzip file: Update.begin() gets the request
    length, at most the room, and stores the upload that far below the filesystem area (Updater.cpp:122-127)."""
    return (fs_start - FLASH_BASE) - sectors(min(room, gz_len + UPLOAD_OVERHEAD))


def check_room(gz_len, raw, fs_start):
    """(lines to print, reasons to fail) for this build as the running one."""
    sketch = sketch_size(raw)
    room = update_room(sketch, fs_start)
    limit = unpack_limit(gz_len, room, fs_start)
    lines = ["update room over this build (sketch %d): %d bytes, gzip image %d, spare %d; unpack limit %d, image %d"
             % (sketch, room, gz_len, room - gz_len, limit, len(raw))]
    fails = []
    if gz_len > room:
        fails.append("the gzip image does not fit the update room over this build")
    if len(raw) > limit:
        fails.append("the image is too large to unpack below the upload over this build")
    return lines, fails


def ld_symbol(ld_script, name):
    """A symbol such as _FS_start as a linker script provides it."""
    with open(ld_script, "r") as f:
        found = re.search(re.escape(name) + r"\s*=\s*(0x[0-9A-Fa-f]+)", f.read())
    if not found:
        raise ValueError("no " + name + " in " + ld_script)
    return int(found.group(1), 16)


def fs_start_of(ld_script):
    """_FS_start of a linker script."""
    return ld_symbol(ld_script, "_FS_start")


def transition_route(direct):
    """The line that says how a 1 MB dongle gets this 4 MB file."""
    if direct:
        return "installable straight from the transition firmware"
    return ("not installable straight from the transition firmware (it refuses the file): a 1 MB dongle installs "
            "the 4 MB file of release v2.1.0 first, then this one")


def check_layout(env_name, raw, gz_len, ld_script):
    """(lines to print, reasons to fail) for what the layout change needs of this environment's build."""
    lines, fails = [], []
    four = env_name.startswith("esp8266_4m")
    if raw[3] >> 4 != (CODE_4M if four else CODE_1M):
        fails.append("the image header carries flash size code %d" % (raw[3] >> 4))
    if four:
        for name, value in LAYOUT_4M.items():
            if ld_symbol(ld_script, name) != value:
                fails.append("%s is not 0x%X: the vault's zone is not kept free" % (name, value))
        # Whether this file installs straight from the transition firmware. A 1 MB dongle moves in two hops (owner
        # 2026-12-28): transition, the 4 MB file of release v2.1.0, then the current release. A file that does not
        # fit is refused by the transition firmware itself before anything is committed (ImageCheck::finish,
        # src/hal/esp8266/imagecheck.cpp), so this is reported, not a build failure.
        room = update_room(TRANSITION_MAX, FS_START_1M)
        limit = unpack_limit(gz_len, room, FS_START_1M)
        lines.append("from the transition firmware: room %d, gzip image %d, spare %d; unpack limit %d, image %d, "
                     "spare %d" % (room, gz_len, room - gz_len, limit, len(raw), limit - len(raw)))
        lines.append(transition_route(gz_len <= room and len(raw) <= limit))
    elif ld_symbol(ld_script, "_FS_end") > 0x402FB000:
        fails.append("_FS_end is above 0x402FB000")
    if env_name == "transition" and sketch_size(raw) > TRANSITION_MAX:
        fails.append("the transition firmware is larger than %d bytes" % TRANSITION_MAX)
    return lines, fails


def make_gzip(source, target, env):
    bin_path = target[0].get_abspath()
    gz_path = bin_path + ".gz"
    with open(bin_path, "rb") as src:
        raw = src.read()
    packed = pack(raw)
    ld_script = env.GetActualLDScript()
    lines, fails = check_room(len(packed), raw, fs_start_of(ld_script))
    more_lines, more_fails = check_layout(env.subst("$PIOENV"), raw, len(packed), ld_script)
    lines += more_lines
    fails += more_fails
    for line in lines:
        print(line)
    if fails:
        if os.path.exists(gz_path):
            os.remove(gz_path)  # no file that looks ready to upload
        for why in fails:
            print("error: " + why)
        return 1
    with open(gz_path, "wb") as dst:
        dst.write(packed)
    print("gzip image: %s (%d bytes, raw %d bytes)" % (gz_path, len(packed), len(raw)))
    return 0


if "Import" in globals():  # run by PlatformIO; without it the file is only imported for its functions
    Import("env")  # noqa: F821  (provided by PlatformIO)
    env.AddPostAction("$BUILD_DIR/${PROGNAME}.bin", make_gzip)  # noqa: F821
