# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# For test_signed_esp.cpp: another project's firmware for the ESP8266, raw and as plain gzip files of every block and
# header form, and gzip files that are no firmware. Use: make_foreign.py <prefix>
import gzip
import hashlib
import io
import struct
import sys
import zlib


def image(mode=3, size_code=4, body=40000, segments=2):
    """An application image as the ROM loader takes it: header, segments, checksum in the last byte of a 16 byte row.
    No length or CRC field of the Arduino core."""
    out = bytearray(struct.pack("<BBBBI", 0xE9, segments, mode, size_code << 4, 0x40100000))
    check = 0xEF
    for n in range(segments):
        data = bytes((i * i // 7 + n) % 251 for i in range(body // segments))
        out += struct.pack("<II", 0x40100000 + 0x10000 * n, len(data)) + data
        for byte in data:
            check ^= byte
    out += bytes(15 - len(out) % 16) + bytes([check])
    return bytes(out)


def noise(n):
    """n bytes without repeats, the same on every run."""
    out = bytearray()
    for i in range(n // 32 + 1):
        out += hashlib.sha256(b"%d" % i).digest()
    return bytes(out[:n])


def far(length=250000):
    """An image whose plain gzip file has matches that reach almost 32 KB back, over several times that much."""
    block = noise(30000)
    body = (block * (length // len(block) + 1))[:length]
    out = bytearray(image(body=0, segments=1)[:8]) + struct.pack("<II", 0x40100000, len(body)) + body
    return bytes(out + bytes(15 - len(out) % 16) + b"\0")


def edge():
    """A gzip file made by hand: a stored block of 32768 bytes, then matches at exactly that distance, the longest
    deflate has (zlib itself stays 262 bytes short of it)."""
    first = image(body=0, segments=1)
    first = (first + noise(32768))[:32768]
    bits = []

    def put(value, n):  # least significant bit first
        bits.extend(value >> i & 1 for i in range(n))

    def code(value, n):  # a Huffman code: most significant bit first
        bits.extend(value >> i & 1 for i in reversed(range(n)))

    put(1, 1)
    put(1, 2)  # the last block, fixed codes
    for _ in range(300):
        code(0xC0 + 285 - 280, 8)  # length 258
        code(29, 5)
        put(32768 - 24577, 13)
    code(0, 7)  # end of block
    tail = bytes(sum(b << i for i, b in enumerate(bits[at:at + 8])) for at in range(0, len(bits), 8))
    deflate = b"\0" + struct.pack("<HH", 32768, 32767) + first + tail
    data = bytearray(first)
    for _ in range(300 * 258):
        data.append(data[-32768])
    assert zlib.decompress(deflate, -15) == data
    return b"\x1f\x8b\x08\0" + bytes(6) + deflate + struct.pack("<II", zlib.crc32(data), len(data))


def with_boot():
    """A boot loader in the first sector with the application behind it, as the Arduino core lays an image out."""
    boot = image(body=3400, segments=1)
    return boot + bytes(4096 - len(boot)) + image()


def gz(data, level=9, strategy=zlib.Z_DEFAULT_STRATEGY):
    squeeze = zlib.compressobj(level, zlib.DEFLATED, 31, 8, strategy)
    return squeeze.compress(data) + squeeze.flush()


def with_fields(data):
    """A gzip file with every optional header field: extra (another project's), name, comment, header CRC."""
    head = b"\x1f\x8b\x08\x1e" + bytes(6) + struct.pack("<H", 7) + b"XY\x03\0abc" + b"firmware.bin\0" + b"a build\0"
    head += struct.pack("<H", zlib.crc32(head) & 0xFFFF)
    squeeze = zlib.compressobj(9, zlib.DEFLATED, -15)
    return (head + squeeze.compress(data) + squeeze.flush()
            + struct.pack("<II", zlib.crc32(data), len(data)))


def named(data):
    out = io.BytesIO()
    with gzip.GzipFile(filename="other-firmware.bin", mode="wb", fileobj=out, mtime=0) as f:
        f.write(data)
    return out.getvalue()


# Text with repeats from its first bytes on: a stream with matches and its own codes.
TEXT = b"".join(b"line %d of a file that is no firmware\n" % (i % 9) for i in range(3000))
good = image()
files = {
    "raw": good,
    "dynamic.gz": gz(good),
    "fixed.gz": gz(good, 9, zlib.Z_FIXED),
    "stored.gz": gz(good, 0),
    "named.gz": named(good),
    "fields.gz": with_fields(good),
    "far.gz": gz(far()),
    "edge.gz": edge(),
    "boot.raw": with_boot(),
    "text.gz": gz(TEXT),
    "fixed-text.gz": gz(TEXT, 9, zlib.Z_FIXED),
    "repeat.gz": gz(b"\xe9" * 5000),
    "larger-chip.gz": gz(image(size_code=8)),
    "larger-chip.raw": image(size_code=8),
    "qio.gz": gz(image(mode=0)),
    "unpacks-too-far.gz": gz(image(body=4000000)),
}
for name, data in files.items():
    with open("%s.%s" % (sys.argv[1], name), "wb") as out:
        out.write(data)
