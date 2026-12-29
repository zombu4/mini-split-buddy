# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# Writes the images test_imagecheck.cpp reads: a raw image with the length and CRC that the core's tools/elf2bin.py
# stores at 0x1010 and 0x1014 (lines 34-35 and 174-183), and the same image packed by tools/gzip_fw.py.
# Use: make_images.py <raw out> <gzip out> [<gzip of a 4 MB image out>]
import gzip
import importlib.util
import os
import struct
import sys

here = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("gzip_fw", os.path.join(here, "..", "..", "tools", "gzip_fw.py"))
gzip_fw = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gzip_fw)

# magic, 1 segment, dout, 40 MHz with flash size code 2 (1 MB); then a pattern that compresses only in part
raw = bytearray(b"\xe9\x01\x03\x20") + bytearray((i * 7 + (i >> 9)) & 0xFF for i in range(4, 20000))
struct.pack_into("<II", raw, 0x1010, 0, 0)
crc = gzip_fw.crc8266(raw)
struct.pack_into("<II", raw, 0x1010, len(raw), crc)
packed = gzip_fw.pack(bytes(raw))
if gzip.decompress(packed) != bytes(raw):
    sys.exit("the packed image does not inflate to the raw one")
with open(sys.argv[1], "wb") as f:
    f.write(raw)
with open(sys.argv[2], "wb") as f:
    f.write(packed)
if len(sys.argv) > 3:
    # the same image with flash size code 4: a 4 MB build's file
    raw[3] = 0x40
    struct.pack_into("<II", raw, 0x1010, 0, 0)
    struct.pack_into("<II", raw, 0x1010, len(raw), gzip_fw.crc8266(raw))
    four = gzip_fw.pack(bytes(raw))
    if four[12:14] != b"M4" or packed[12:14] != b"MS":
        sys.exit("the gzip header does not name the layout")
    with open(sys.argv[3], "wb") as f:
        f.write(four)
