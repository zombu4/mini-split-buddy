# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# PlatformIO pre-build script: gzips every file of web/ into web_assets.h, one PROGMEM array per file, for
# src/web.cpp to serve. The header is generated under the build directory ($BUILD_DIR/web_assets), not in src/: it is
# build output, so it stays out of the source tree (and out of the "-dirty" mark of tools/build_id.py), and every
# environment gets its own. It is rewritten only when its content changes, so web.cpp is recompiled only when web/ has
# changed. The build fails if the gzipped files take more than BUDGET bytes.
# The gzip streams have no time stamp and no file name (RFC 1952: MTIME 0, FLG 0), so the same sources give the same
# bytes. Also imported by test/native/check_web.py.
import os
import struct
import sys
import zlib

# The pages live in flash and are sent from there, so their size costs flash and update room, not RAM. tools/gzip_fw.py
# checks after the build that the image with them still fits the update room.
BUDGET = 32768
TYPES = {".html": "text/html; charset=utf-8", ".css": "text/css; charset=utf-8",
         ".js": "text/javascript; charset=utf-8"}


def pack(data):
    """One gzip member: deflate level 9, MTIME 0, XFL 2 (best), OS 255 (unknown)."""
    deflate = zlib.compressobj(9, zlib.DEFLATED, -15)
    body = deflate.compress(data) + deflate.flush()
    head = struct.pack("<BBBBIBB", 0x1F, 0x8B, 8, 0, 0, 2, 255)
    return head + body + struct.pack("<II", zlib.crc32(data), len(data) & 0xFFFFFFFF)


def symbol(name):
    """app.css -> app_css"""
    return name.replace(".", "_")


def generate(web_dir):
    """The text of web_assets.h for the files of web_dir, and the total size of the gzipped files."""
    names = sorted(n for n in os.listdir(web_dir) if not n.startswith("."))
    total = 0
    version = 0
    arrays = []
    for name in names:
        kind = TYPES.get(os.path.splitext(name)[1])
        if kind is None:
            raise ValueError("web/%s: no content type for this kind of file" % name)
        with open(os.path.join(web_dir, name), "rb") as source:
            packed = pack(source.read())
        total += len(packed)
        version = zlib.crc32(name.encode() + packed, version)
        rows = [",".join("0x%02x" % b for b in packed[i:i + 16]) for i in range(0, len(packed), 16)]
        arrays.append('static const char WEB_%s_TYPE[] PROGMEM = "%s";\n'
                      "static const uint8_t WEB_%s[] PROGMEM = {\n%s};\n"
                      % (symbol(name), kind, symbol(name), ",\n".join(rows)))
    head = ("// Generated from web/ by tools/web_embed.py: do not edit.\n"
            "#pragma once\n#include <Arduino.h>\n"
            '#define WEB_ASSETS_HASH "%08x"  // changes with any file of web/\n' % version)
    return head + "".join(arrays), total


def write_if_changed(path, text):
    """False if the file already holds text."""
    if os.path.exists(path):
        with open(path, "r") as old:
            if old.read() == text:
                return False
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as out:
        out.write(text)
    return True


def build(env):
    out_dir = os.path.join(env.subst("$BUILD_DIR"), "web_assets")
    text, total = generate(os.path.join(env.subst("$PROJECT_DIR"), "web"))
    print("web pages: %d bytes gzipped (at most %d)" % (total, BUDGET))
    if total > BUDGET:
        sys.stderr.write("web pages exceed the budget\n")
        env.Exit(1)
    write_if_changed(os.path.join(out_dir, "web_assets.h"), text)
    env.Append(CPPPATH=[out_dir])


if "Import" in globals():  # run by PlatformIO; without it the file is only imported for generate()
    Import("env")  # noqa: F821  (provided by PlatformIO)
    build(env)  # noqa: F821
